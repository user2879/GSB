export interface Point {
  x: number;
  y: number;
}

export type PolygonPoint = [number, number];

export interface HealthScaleEntry {
  code: string;
  name: string;
  color: string;
  range: string;
  hint: string;
}

export interface Zone {
  id: string;
  code: string;
  name: string;
  cols: number;
  rows: number;
  pondIds: string[];
  boundary: PolygonPoint[];
}

export interface StageSymbol {
  code: string;
  name: string;
  image: string | null;
}

export interface Period {
  id: string;
  code: string;
  name: string;
  dateTime: string;
  shift: string;
  sequence: number;
}

export interface Pond {
  id: string;
  code: string;
  zoneId: string;
  row: number;
  col: number;
  stageCode: string;
  stageName: string;
  polygon: PolygonPoint[];
}

export interface PondSample {
  pondId: string;
  periodId: string;
  collected: boolean;
  values: Array<number | null>;
  reason?: string;
}

export interface NurseryMeta {
  schema: string;
  title: string;
  generatedAt: string;
  pondCount: number;
  zoneCount: number;
  periodCount: number;
  healthScale: HealthScaleEntry[];
  gridAsset: string;
  notes: string[];
}

export interface NurseryData {
  meta: NurseryMeta;
  zones: Zone[];
  stages: StageSymbol[];
  periods: Period[];
  ponds: Pond[];
  samples: PondSample[];
}

export type WaterState = 'normal' | 'constant' | 'missing';

export interface DerivedWater {
  pondId: string;
  periodId: string;
  state: WaterState;
  healthClass: number | null;
  healthCode: string | null;
  healthName: string | null;
  healthColor: string | null;
  mean: number | null;
  validCount: number;
  sampleCount: number;
  missingCount: number;
  missingSegments: number;
  constantRatio: number;
  constantValue: number | null;
  collected: boolean;
  reason: string;
}

export type AssetState = 'pending' | 'loaded' | 'missing' | 'error';

export interface AssetRecord {
  source: string;
  state: AssetState;
  requestCount: number;
  responseBytes: number;
  objectUrl: string | null;
  error: string;
}

export interface SwitchMetric {
  periodId: string;
  zoneId: string;
  duration: number;
  requestedAt: number;
  readyAt: number;
}
