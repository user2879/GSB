export interface Point {
  x: number;
  y: number;
}

export interface Region {
  id: string;
  label: string;
  layerId: string;
  polygon: Point[];
  kind: 'normal' | 'duplicate-vertices' | 'self-intersecting' | 'single-symbol';
}

export interface Layer {
  id: string;
  name: string;
  order: number;
}

export interface SymbolDef {
  id: string;
  category: string;
  patternFile: string | null;
}

export type PatternStatus = 'pending' | 'ready' | 'missing' | 'error';

export interface Placement {
  id: string;
  symbolId: string;
  regionId: string;
  layerId: string;
  x: number;
  y: number;
  seq: number;
}

export type EditType = 'drag' | 'moveLayer';

export interface EditCommand {
  type: EditType;
  gestureId: string;
  placementId: string;
  at: number;
  x?: number;
  y?: number;
  layerId?: string;
}

export interface HistoryEntry {
  gestureId: string;
  type: EditType;
  placementId: string;
  at: number;
  fromX: number;
  fromY: number;
  toX: number;
  toY: number;
  fromLayer: string;
  toLayer: string;
}

export interface MapData {
  canvas: { width: number; height: number; grid: number };
  layers: Layer[];
  regions: Region[];
  symbols: SymbolDef[];
  placements: Placement[];
}

export interface WorkbenchState {
  placements: Record<string, Placement>;
  history: HistoryEntry[];
  appliedGestures: string[];
}

export interface BaselineFinal {
  dataset: string;
  generatedAt: string;
  placements: Placement[];
  edits: EditCommand[];
}

export type PrebootCommand = EditCommand | { __type: 'switchLayer'; layerId: string };
