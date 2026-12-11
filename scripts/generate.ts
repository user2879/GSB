import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { createState, applyCommand } from '../src/core/reducer';
import type {
  BaselineFinal,
  EditCommand,
  Layer,
  MapData,
  Placement,
  Point,
  Region,
  SymbolDef,
} from '../src/core/types';

interface GenOptions {
  name: string;
  regionCount: number;
  placementCount: number;
  editCount: number;
}

const CANVAS = { width: 1000, height: 680, grid: 10 };

function mulberry32(seed: number): () => number {
  let value = seed >>> 0;
  return () => {
    value += 0x6d2b79f5;
    let result = value;
    result = Math.imul(result ^ (result >>> 15), result | 1);
    result ^= result + Math.imul(result ^ (result >>> 7), result | 61);
    return ((result ^ (result >>> 14)) >>> 0) / 4294967296;
  };
}

function gridPoint(rand: () => number): Point {
  return {
    x: Math.round((20 + rand() * (CANVAS.width - 40)) / CANVAS.grid) * CANVAS.grid,
    y: Math.round((20 + rand() * (CANVAS.height - 40)) / CANVAS.grid) * CANVAS.grid,
  };
}

function polygonFor(rand: () => number, kind: Region['kind']): Point[] {
  const origin = gridPoint(rand);
  const span = 60 + Math.floor(rand() * 10) * CANVAS.grid;
  const points: Point[] = [
    { x: origin.x, y: origin.y },
    { x: origin.x + span, y: origin.y },
    { x: origin.x + span, y: origin.y + span },
    { x: origin.x, y: origin.y + span },
  ];
  if (kind === 'duplicate-vertices') {
    points.splice(2, 0, { ...points[1] });
    points.push({ ...points[points.length - 1] });
  } else if (kind === 'self-intersecting') {
    points.splice(2, 0, { x: points[3].x, y: points[1].y });
    points.splice(3, 0, { x: points[1].x, y: points[3].y });
  }
  return points;
}

function tinySvg(symbolId: string, seed: number): string {
  const hue = (seed * 47) % 360;
  return [
    `<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24">`,
    `<rect width="24" height="24" fill="hsl(${hue},55%,80%)"/>`,
    `<path d="M4 12h16M12 4v16" stroke="hsl(${hue},60%,35%)" stroke-width="2"/>`,
    `<text x="12" y="22" font-size="7" text-anchor="middle">${symbolId}</text>`,
    `</svg>`,
  ].join('');
}

function generate(options: GenOptions): void {
  const rand = mulberry32(
    options.name.split('').reduce((acc, char) => acc + char.charCodeAt(0), 17),
  );
  const outDir = join('public', 'data', options.name);
  const patternDir = join(outDir, 'patterns');
  mkdirSync(patternDir, { recursive: true });

  const layerCount = 6;
  const layers: Layer[] = Array.from({ length: layerCount }, (_, index) => ({
    id: `L${index + 1}`,
    name: `压纹图层 ${index + 1}`,
    order: index,
  }));

  const regions: Region[] = [];
  const singleSymbolRegionIndex = 2;
  for (let index = 0; index < options.regionCount; index += 1) {
    let kind: Region['kind'] = 'normal';
    if (index === singleSymbolRegionIndex) kind = 'single-symbol';
    else if (index % 17 === 5) kind = 'duplicate-vertices';
    else if (index % 23 === 9) kind = 'self-intersecting';
    const layerId = layers[index % (layerCount - 1)].id;
    regions.push({
      id: `R${String(index + 1).padStart(3, '0')}`,
      label: `区域 ${index + 1}`,
      layerId,
      polygon: polygonFor(rand, kind),
      kind,
    });
  }
  const singleRegionLayer = layers[layerCount - 1];
  regions[options.regionCount - 1].layerId = singleRegionLayer.id;

  const symbolCount = Math.max(24, Math.round(options.placementCount / 12));
  const symbols: SymbolDef[] = Array.from({ length: symbolCount }, (_, index) => {
    const id = `S${String(index + 1).padStart(3, '0')}`;
    const missing = index % 11 === 6;
    return {
      id,
      category: `类别 ${String.fromCharCode(65 + (index % 6))}`,
      patternFile: missing ? null : `patterns/${id}.svg`,
    };
  });
  for (const symbol of symbols) {
    if (symbol.patternFile) {
      writeFileSync(
        join(patternDir, `${symbol.id}.svg`),
        tinySvg(symbol.id, symbol.id.charCodeAt(1) + symbol.id.charCodeAt(2)),
      );
    }
  }

  const placements: Placement[] = [];
  const counts = new Map<string, number>();
  const singleSymbolRegion = regions[singleSymbolRegionIndex];
  const normalRegions = regions.filter((region) => region.kind !== 'single-symbol');
  for (let index = 0; index < options.placementCount; index += 1) {
    const region =
      index === 0 ? singleSymbolRegion : normalRegions[Math.floor(rand() * normalRegions.length)];
    counts.set(region.id, (counts.get(region.id) ?? 0) + 1);
    const symbol = symbols[Math.floor(rand() * symbols.length)];
    const point = gridPoint(rand);
    const layerMembers = placements.filter((item) => item.layerId === region.layerId).length;
    placements.push({
      id: `P${String(index + 1).padStart(4, '0')}`,
      symbolId: symbol.id,
      regionId: region.id,
      layerId: region.layerId,
      x: point.x,
      y: point.y,
      seq: layerMembers,
    });
  }

  const edits: EditCommand[] = [];
  let gestureCounter = 0;
  const nextGestureId = () => `g${++gestureCounter}`;
  const movableLayerIds = layers.map((layer) => layer.id);
  for (let index = 0; index < options.editCount; index += 1) {
    const placement = placements[Math.floor(rand() * placements.length)];
    const moveLayer = rand() < 0.3;
    if (moveLayer) {
      const target = movableLayerIds.filter((id) => id !== placement.layerId);
      edits.push({
        type: 'moveLayer',
        gestureId: nextGestureId(),
        placementId: placement.id,
        at: index + 1,
        layerId: target[Math.floor(rand() * target.length)],
      });
    } else {
      edits.push({
        type: 'drag',
        gestureId: nextGestureId(),
        placementId: placement.id,
        at: index + 1,
        ...gridPoint(rand),
      });
    }
  }

  const mapData: MapData = {
    canvas: CANVAS,
    layers,
    regions,
    symbols,
    placements,
  };

  const state = createState(placements);
  for (const command of edits) applyCommand(state, command);
  const finalPlacements = Object.values(state.placements).map((placement) => ({ ...placement }));
  const baseline: BaselineFinal = {
    dataset: options.name,
    generatedAt: new Date(0).toISOString(),
    placements: finalPlacements,
    edits,
  };

  writeFileSync(join(outDir, 'map.json'), `${JSON.stringify(mapData)}\n`);
  writeFileSync(join(outDir, 'final.json'), `${JSON.stringify(baseline)}\n`);
  console.log(
    `dataset ${options.name}: ${regions.length} regions, ${placements.length} placements, ${symbols.length} symbols, ${edits.length} edits`,
  );
}

generate({
  name: process.env.DS_NAME ?? 'standard',
  regionCount: Number(process.env.DS_REGIONS ?? 60),
  placementCount: Number(process.env.DS_PLACEMENTS ?? 600),
  editCount: Number(process.env.DS_EDITS ?? 240),
});
generate({
  name: 'large',
  regionCount: 120,
  placementCount: 1200,
  editCount: 480,
});
