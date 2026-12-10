import type {
  DerivedWater,
  HealthScaleEntry,
  NurseryData,
  Pond,
  PondSample,
  Zone,
} from './types';

export function sampleKey(pondId: string, periodId: string): string {
  return `${pondId}\u0000${periodId}`;
}

export function deriveWater(
  sample: PondSample | undefined,
  healthScale: HealthScaleEntry[],
): DerivedWater {
  const values = sample?.values ?? [];
  const validValues = values.filter((value): value is number => typeof value === 'number' && Number.isFinite(value));
  const sampleCount = values.length;
  const validCount = validValues.length;
  const missingCount = sampleCount - validCount;

  let missingSegments = 0;
  let inMissingSegment = false;
  for (const value of values) {
    const missing = typeof value !== 'number' || !Number.isFinite(value);
    if (missing && !inMissingSegment) missingSegments += 1;
    inMissingSegment = missing;
  }

  let longestRun = 0;
  let longestRunValue: number | null = null;
  let currentRunLength = 0;
  let currentRunValue: number | null = null;
  for (const value of values) {
    if (typeof value !== 'number' || !Number.isFinite(value)) {
      currentRunLength = 0;
      currentRunValue = null;
      continue;
    }
    const rounded = Math.round(value * 100) / 100;
    if (currentRunValue === rounded) {
      currentRunLength += 1;
    } else {
      currentRunValue = rounded;
      currentRunLength = 1;
    }
    if (currentRunLength > longestRun) {
      longestRun = currentRunLength;
      longestRunValue = rounded;
    }
  }

  if (!sample || validCount === 0) {
    return {
      pondId: sample?.pondId ?? '',
      periodId: sample?.periodId ?? '',
      state: 'missing',
      healthClass: null,
      healthCode: null,
      healthName: null,
      healthColor: null,
      mean: null,
      validCount,
      sampleCount,
      missingCount,
      missingSegments,
      constantRatio: 0,
      constantValue: null,
      collected: sample?.collected ?? false,
      reason: sample?.reason ?? '本时段无可用水色样本',
    };
  }

  const mean = validValues.reduce((sum, value) => sum + value, 0) / validCount;
  const healthIndex = Math.max(0, Math.min(healthScale.length - 1, Math.ceil(mean) - 1));
  const health = healthScale[healthIndex];
  const constantRatio = sampleCount > 0 ? longestRun / sampleCount : 0;
  const state = constantRatio >= 0.75 ? 'constant' : 'normal';

  return {
    pondId: sample.pondId,
    periodId: sample.periodId,
    state,
    healthClass: healthIndex + 1,
    healthCode: health.code,
    healthName: health.name,
    healthColor: health.color,
    mean,
    validCount,
    sampleCount,
    missingCount,
    missingSegments,
    constantRatio,
    constantValue: state === 'constant' ? longestRunValue : null,
    collected: sample.collected,
    reason: sample.reason ?? '',
  };
}

export interface NurseryIndex {
  data: NurseryData;
  zones: Map<string, Zone>;
  ponds: Map<string, Pond>;
  pondsByZone: Map<string, Pond[]>;
  periods: Map<string, NurseryData['periods'][number]>;
  periodOrder: string[];
  stages: Map<string, NurseryData['stages'][number]>;
  samples: Map<string, DerivedWater>;
  sampleSources: Map<string, PondSample>;
}

export function indexNursery(data: NurseryData): NurseryIndex {
  const zones = new Map(data.zones.map((zone) => [zone.id, zone]));
  const ponds = new Map(data.ponds.map((pond) => [pond.id, pond]));
  const periods = new Map(data.periods.map((period) => [period.id, period]));
  const stages = new Map(data.stages.map((stage) => [stage.code, stage]));
  const pondsByZone = new Map<string, Pond[]>();
  for (const zone of data.zones) pondsByZone.set(zone.id, []);
  for (const pond of data.ponds) pondsByZone.get(pond.zoneId)?.push(pond);
  for (const list of pondsByZone.values()) {
    list.sort((a, b) => a.row - b.row || a.col - b.col || a.code.localeCompare(b.code));
  }

  const sampleSources = new Map<string, PondSample>();
  const samples = new Map<string, DerivedWater>();
  for (const sample of data.samples) {
    const key = sampleKey(sample.pondId, sample.periodId);
    sampleSources.set(key, sample);
    samples.set(key, deriveWater(sample, data.meta.healthScale));
  }

  return {
    data,
    zones,
    ponds,
    pondsByZone,
    periods,
    periodOrder: [...data.periods].sort((a, b) => a.sequence - b.sequence).map((period) => period.id),
    stages,
    samples,
    sampleSources,
  };
}

export function assertNurseryData(value: unknown): NurseryData {
  if (!value || typeof value !== 'object') throw new Error('育苗资料不是对象');
  const data = value as NurseryData;
  if (!Array.isArray(data.zones) || !Array.isArray(data.ponds) || !Array.isArray(data.periods) || !Array.isArray(data.samples)) {
    throw new Error('育苗资料缺少 zones/ponds/periods/samples');
  }
  if (data.ponds.length < 1 || data.periods.length < 1) throw new Error('育苗资料为空');
  const zoneIds = new Set(data.zones.map((zone) => zone.id));
  if (data.ponds.some((pond) => !zoneIds.has(pond.zoneId))) throw new Error('池引用了不存在的池区');
  return data;
}

export async function loadNurseryData(): Promise<NurseryData> {
  const url = new URL('data/nursery.json', document.baseURI);
  const response = await fetch(url, { cache: 'force-cache' });
  if (!response.ok) throw new Error(`育苗资料加载失败：HTTP ${response.status}`);
  return assertNurseryData(await response.json());
}

export function latestPeriodId(index: NurseryIndex): string {
  return index.periodOrder[index.periodOrder.length - 1];
}

export function resolveAssetUrl(source: string): string {
  return new URL(source.replace(/^\.\//, ''), document.baseURI).href;
}
