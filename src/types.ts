export type Point = [number, number];

export interface SymbolDef {
  id: string;
  name: string;
  category: string;
  relief: number;
  description: string;
  dots: Point[];
}

export interface BrailleNote {
  id: string;
  regionId: string;
  text: string;
  label: string;
  x: number;
  y: number;
}

export interface RegionData {
  id: string;
  name: string;
  outline: Point[];
}

interface PlacementBase {
  id: string;
  symbolRef: string;
  kind: 'point' | 'line' | 'area';
}

export interface PointPlacement extends PlacementBase {
  kind: 'point';
  point: Point;
}

export interface LinePlacement extends PlacementBase {
  kind: 'line';
  points: [Point, Point];
}

export interface AreaPlacement extends PlacementBase {
  kind: 'area';
  points: Point[];
}

export type Placement = PointPlacement | LinePlacement | AreaPlacement;

export type SheetState = 'normal' | 'empty-braille' | 'single-point' | 'missing-symbol';

export interface SheetData {
  id: string;
  title: string;
  scale: number;
  state: SheetState;
  canvas: { width: number; height: number };
  region: RegionData;
  braille: BrailleNote[];
  symbolSet: string[];
  referencedSymbols: string[];
  placements: Placement[];
}

export interface BBox {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface TraceRecord {
  sheetId: string;
  placementId: string;
  symbolRef: string;
  kind: Placement['kind'];
  regionId: string;
  anchor: Point | null;
  points: Point[];
  bbox: BBox;
  geometryBBox: BBox;
  rendered: boolean;
}

export interface TraceMatch extends TraceRecord {
  index: number;
  label: string;
}

export interface TraceQueryResult {
  sheetId: string;
  symbolRef: string;
  count: number;
  bbox: BBox | null;
  outlineBBox: BBox | null;
  width: number;
  height: number;
  points: Point[];
  matches: TraceMatch[];
  traces: TraceMatch[];
  source: 'rendered-preview';
}

export interface ManifestSheet {
  id: string;
  title: string;
  state: SheetState;
  referenced: number;
}

export interface Manifest {
  version: number;
  scale: number;
  defaultSheet: string;
  special: { emptyBraille: string; singlePoint: string; missingSymbol: string };
  symbols: Array<{ id: string; name: string; category: string }>;
  sheets: ManifestSheet[];
}

export interface InitialMetrics {
  navToInteractiveMs: number;
  firstScreenTracedSymbols: number;
  firstScreenTotalBytes: number;
  firstScreenScriptStyleSymbolBytes: number;
  scriptStyleBytes: number;
  currentSheetSymbolBytes: number;
  otherSheetResourceBytes: number;
  unreferencedSymbolBytes: number;
  unrelatedScriptStyleBytes: number;
  referencedSymbols: string[];
  resources: Array<{
    name: string;
    initiatorType: string;
    transferSize: number;
    decodedBodySize: number;
  }>;
}
