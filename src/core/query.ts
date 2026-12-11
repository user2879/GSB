import type { DataFile } from './format';

export interface QueryFilter {
  stationId: number | null;
  stakeMin: number | null;
  stakeMax: number | null;
  timeMin: number | null;
  timeMax: number | null;
}

export interface QueryResult {
  ids: Uint32Array;
  total: number;
}

// 在按升序排列的索引区间 [lo, hi) 上，返回第一个满足 keyAt(pos) >= key 的位置。
function lowerBound(
  lo: number,
  hi: number,
  key: number,
  keyAt: (pos: number) => number,
): number {
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (keyAt(mid) < key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

// 在按升序排列的索引区间 [lo, hi) 上，返回第一个满足 keyAt(pos) > key 的位置。
function upperBound(
  lo: number,
  hi: number,
  key: number,
  keyAt: (pos: number) => number,
): number {
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (keyAt(mid) <= key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

function matchesRange(value: number, min: number | null, max: number | null): boolean {
  if (min !== null && value < min) return false;
  if (max !== null && value > max) return false;
  return true;
}

// 组合查询。命中集合的呈现顺序即所选索引的天然顺序，保证同秒重复上报
// 按 seq（该秒内上报先后）稳定归属，重复记录一条不丢。
export function runQuery(data: DataFile, filter: QueryFilter): QueryResult {
  const n = data.recordCount;
  const hits: number[] = [];

  if (filter.stationId !== null) {
    // 站点索引：(stationId, time, seq) 升序
    const stationId = filter.stationId;
    const start = lowerBound(0, n, stationId, (p) => data.recordStation(data.stationIndexId(p)));
    const end = upperBound(0, n, stationId, (p) => data.recordStation(data.stationIndexId(p)));
    const timeLo = filter.timeMin;
    const timeHi = filter.timeMax;
    let p = start;
    if (timeLo !== null) {
      p = lowerBound(start, end, timeLo, (pos) => data.recordTime(data.stationIndexId(pos)));
    }
    const stop = timeHi !== null
      ? upperBound(start, end, timeHi, (pos) => data.recordTime(data.stationIndexId(pos)))
      : end;
    for (; p < stop; p += 1) {
      const id = data.stationIndexId(p);
      if (matchesRange(data.recordStake(id), filter.stakeMin, filter.stakeMax)) {
        hits.push(id);
      }
    }
    return { ids: Uint32Array.from(hits), total: hits.length };
  }

  // 无站点筛选：时间索引 (time, seq, stationId) 升序，覆盖纯时间窗、纯桩号与无条件查询。
  const timeLo = filter.timeMin;
  const timeHi = filter.timeMax;
  let p = 0;
  let stop = n;
  if (timeLo !== null) {
    p = lowerBound(0, n, timeLo, (pos) => data.recordTime(data.timeIndexId(pos)));
  }
  if (timeHi !== null) {
    stop = upperBound(0, n, timeHi, (pos) => data.recordTime(data.timeIndexId(pos)));
  }
  const hasStakeFilter = filter.stakeMin !== null || filter.stakeMax !== null;
  if (!hasStakeFilter) {
    const ids = new Uint32Array(stop - p);
    for (let i = 0; p < stop; p += 1, i += 1) {
      ids[i] = data.timeIndexId(p);
    }
    return { ids, total: ids.length };
  }
  for (; p < stop; p += 1) {
    const id = data.timeIndexId(p);
    if (matchesRange(data.recordStake(id), filter.stakeMin, filter.stakeMax)) {
      hits.push(id);
    }
  }
  return { ids: Uint32Array.from(hits), total: hits.length };
}

export function emptyFilter(): QueryFilter {
  return { stationId: null, stakeMin: null, stakeMax: null, timeMin: null, timeMax: null };
}
