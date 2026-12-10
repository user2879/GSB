import type {
  Cue,
  CueEntry,
  FixtureKind,
  FixtureType,
  Position,
  SceneData,
  SceneScale,
} from './types';

const KIND_DEFS: { kind: FixtureKind; label: string }[] = [
  { kind: 'spot', label: '聚光灯' },
  { kind: 'fresnel', label: '螺纹灯' },
  { kind: 'profile', label: '成像灯' },
  { kind: 'wash', label: '染色灯' },
  { kind: 'beam', label: '光束灯' },
  { kind: 'led', label: 'LED 平板' },
];

const COLOR_TEMPS = [2700, 3200, 4000, 5600, 6500, 8000];
const BEAM_ANGLES = [12, 18, 26, 36, 50];

export const DEFAULT_SCALE: SceneScale = { positions: 240, cues: 60, fixtures: 80 };
export const SMALL_SCALE: SceneScale = { positions: 60, cues: 20, fixtures: 30 };

function mulberry32(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = state;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export function isEmptyPosition(positionId: number): boolean {
  return positionId % 8 === 7;
}

export function generateScene(scale: SceneScale): SceneData {
  const rand = mulberry32(20261211);
  const positions: Position[] = [];
  const columns = 60;
  for (let index = 0; index < scale.positions; index += 1) {
    const row = Math.floor(index / columns);
    const col = index % columns;
    positions.push({
      id: index,
      x: 20 + col * 16 + (row % 2) * 8,
      y: 30 + row * 200,
    });
  }

  const fixtures: FixtureType[] = [];
  for (let index = 0; index < scale.fixtures; index += 1) {
    const def = KIND_DEFS[index % KIND_DEFS.length];
    fixtures.push({
      id: `F${String(index + 1).padStart(3, '0')}`,
      kind: def.kind,
      name: `${def.label} ${index + 1}`,
      defaultColorTemp: COLOR_TEMPS[index % COLOR_TEMPS.length],
      defaultBeamAngle: BEAM_ANGLES[index % BEAM_ANGLES.length],
    });
  }

  const cues: Cue[] = [];
  for (let cueIndex = 0; cueIndex < scale.cues; cueIndex += 1) {
    const entries: CueEntry[] = [];
    const cueId = `C${String(cueIndex + 1).padStart(3, '0')}`;
    let step: number;
    if (cueIndex === 0) {
      step = scale.positions;
    } else if (cueIndex === 1) {
      step = Math.max(2, Math.floor(scale.positions / 2));
    } else {
      step = 4 + (cueIndex % 7);
    }
    for (let positionId = 0; positionId < scale.positions; positionId += step) {
      if (isEmptyPosition(positionId)) continue;
      const fixtureIndex =
        (positionId * 3 + cueIndex * 5 + Math.floor(rand() * scale.fixtures)) %
        scale.fixtures;
      entries.push({
        cueId,
        positionId,
        fixtureId: fixtures[fixtureIndex].id,
        colorTemp: COLOR_TEMPS[(positionId + cueIndex) % COLOR_TEMPS.length],
        beamAngle: BEAM_ANGLES[(positionId * 2 + cueIndex) % BEAM_ANGLES.length],
      });
    }

    // 保证同一灯位（0 号）在多个 cue 中重复出现且参数不同，用于检验跨 cue 不串用
    if (cueIndex % 4 === 0 && cueIndex > 0) {
      const exists = entries.some((entry) => entry.positionId === 0);
      if (!exists) {
        const fixtureIndex = (cueIndex * 7) % scale.fixtures;
        entries.unshift({
          cueId,
          positionId: 0,
          fixtureId: fixtures[fixtureIndex].id,
          colorTemp: COLOR_TEMPS[cueIndex % COLOR_TEMPS.length],
          beamAngle: BEAM_ANGLES[cueIndex % BEAM_ANGLES.length],
        });
      }
    }

    cues.push({
      id: cueId,
      name: `Cue ${cueIndex + 1} · 场景 ${cueIndex + 1}`,
      order: cueIndex,
      entries,
    });
  }

  return { positions, fixtures, cues };
}

export function resolveScale(param: string | null): SceneScale {
  if (!param) return DEFAULT_SCALE;
  const match = /^(\d+)-(\d+)-(\d+)$/.exec(param);
  if (!match) return DEFAULT_SCALE;
  const positions = Math.min(240, Math.max(1, Number(match[1])));
  const cues = Math.min(60, Math.max(1, Number(match[2])));
  const fixtures = Math.min(80, Math.max(1, Number(match[3])));
  return { positions, cues, fixtures };
}
