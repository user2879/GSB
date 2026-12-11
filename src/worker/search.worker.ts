/// <reference lib="webworker" />
import { DataFile } from '../core/format';
import { idbGet, idbPut } from '../core/idb';
import { runQuery, type QueryFilter } from '../core/query';
import type { PageRecord, WorkerRequest, WorkerResponse } from '../core/protocol';

const ctx = self as unknown as DedicatedWorkerGlobalScope;

let data: DataFile | null = null;
const queryBuffers = new Map<number, Uint32Array>();

function post(message: WorkerResponse): void {
  ctx.postMessage(message);
}

async function fetchBuffer(url: string): Promise<ArrayBuffer> {
  const res = await fetch(url, { cache: 'force-cache' });
  if (!res.ok) {
    throw new Error(`静态资源读取失败：${url}（HTTP ${res.status}）`);
  }
  return res.arrayBuffer();
}

async function load(dataUrl: string, metaUrl: string, key: string): Promise<void> {
  const started = performance.now();
  // 先读 meta 计算版本化缓存键，数据文件更新后旧 IndexedDB 缓存自动失效。
  const metaRes = await fetch(metaUrl, { cache: 'force-cache' });
  const meta = metaRes.ok
    ? ((await metaRes.json()) as { byteLength?: number; recordCount?: number })
    : {};
  const versionedKey = `${key}:${meta.byteLength ?? 0}:${meta.recordCount ?? 0}`;
  let buffer: ArrayBuffer | undefined;
  let fromCache = false;
  try {
    buffer = await idbGet(versionedKey);
    if (buffer) fromCache = true;
  } catch {
    buffer = undefined;
  }
  if (!buffer) {
    buffer = await fetchBuffer(dataUrl);
    try {
      await idbPut(versionedKey, buffer);
    } catch {
      // 缓存写入失败不阻断检索，仅退化为每次从静态资源读取。
    }
  }
  if (
    (typeof meta.byteLength === 'number' && meta.byteLength !== buffer.byteLength) ||
    (typeof meta.recordCount === 'number' &&
      new DataView(buffer).getUint32(12, true) !== meta.recordCount)
  ) {
    buffer = await fetchBuffer(`${dataUrl}?v=${Date.now()}`);
    await idbPut(versionedKey, buffer).catch(() => undefined);
    fromCache = false;
  }

  data = new DataFile(buffer);
  const stations = data.stations().map((s) => ({
    id: s.id,
    code: s.code,
    name: s.name,
    stakeMin: s.stakeMin,
    stakeMax: s.stakeMax,
  }));
  post({
    kind: 'ready',
    dataset: key,
    stationCount: data.stationCount,
    recordCount: data.recordCount,
    timeMin: data.timeMin,
    timeMax: data.timeMax,
    stations,
    fromCache,
    loadMs: performance.now() - started,
  });
}

function requireData(): DataFile {
  if (!data) throw new Error('本地索引尚未装载完成');
  return data;
}

function executeQuery(queryId: number, filter: QueryFilter): void {
  const started = performance.now();
  const file = requireData();
  const result = runQuery(file, filter);
  queryBuffers.set(queryId, result.ids);
  post({
    kind: 'query-result',
    queryId,
    total: result.total,
    elapsedMs: performance.now() - started,
  });
}

function buildPage(queryId: number, offset: number, limit: number): void {
  const file = requireData();
  const ids = queryBuffers.get(queryId);
  if (!ids) {
    post({ kind: 'page-result', queryId, offset, records: [] });
    return;
  }
  const end = Math.min(offset + limit, ids.length);
  const records: PageRecord[] = [];
  for (let i = offset; i < end; i += 1) {
    const id = ids[i];
    const stationId = file.recordStation(id);
    const station = file.station(stationId);
    records.push({
      id,
      stationId,
      code: station.code,
      name: station.name,
      stake: file.recordStake(id),
      time: file.recordTime(id),
      seq: file.recordSeq(id),
      water: file.recordWater(id),
      gate: file.recordGate(id),
    });
  }
  post({ kind: 'page-result', queryId, offset, records });
}

ctx.onmessage = (event: MessageEvent<WorkerRequest>) => {
  const msg = event.data;
  try {
    if (msg.kind === 'load') {
      void load(msg.dataUrl, msg.metaUrl, `v1:${msg.dataset}`).catch((err: unknown) => {
        post({ kind: 'load-error', message: err instanceof Error ? err.message : String(err) });
      });
      return;
    }
    if (msg.kind === 'query') {
      // 只保留最近查询的命中缓冲，避免长班次内常驻内存持续上涨。
      if (queryBuffers.size >= 4) {
        const oldest = queryBuffers.keys().next().value as number | undefined;
        if (oldest !== undefined) queryBuffers.delete(oldest);
      }
      executeQuery(msg.queryId, {
        stationId: msg.hasStation ? msg.stationId : null,
        stakeMin: msg.hasStakeMin ? msg.stakeMin : null,
        stakeMax: msg.hasStakeMax ? msg.stakeMax : null,
        timeMin: msg.hasTimeMin ? msg.timeMin : null,
        timeMax: msg.hasTimeMax ? msg.timeMax : null,
      });
      return;
    }
    if (msg.kind === 'page') {
      buildPage(msg.queryId, msg.offset, msg.limit);
    }
  } catch (err) {
    post({ kind: 'load-error', message: err instanceof Error ? err.message : String(err) });
  }
};
