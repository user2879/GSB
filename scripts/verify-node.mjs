// 独立校验器：不依赖应用代码，直接解析二进制数据文件与期望命中，
// 用一份独立实现的组合查询逻辑逐条核对查询清单（含顺序）。
import { readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const MAGIC = 0x444b4644;
const HEADER_SIZE = 64;
const STATION_ENTRY_SIZE = 32;
const RECORD_SIZE = 28;

function load(dataset) {
  const dir = join(ROOT, 'public', 'data', dataset);
  const buf = readFileSync(join(dir, 'records.dfkd'));
  const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
  if (view.getUint32(0, true) !== MAGIC) throw new Error('魔数错误');
  const stationCount = view.getUint32(8, true);
  const recordCount = view.getUint32(12, true);
  const namesLength = view.getUint32(24, true);
  const namesOffset = HEADER_SIZE + stationCount * STATION_ENTRY_SIZE;
  const recordsOffset = namesOffset + namesLength;
  const stationIndexOffset = recordsOffset + recordCount * RECORD_SIZE;
  const timeIndexOffset = stationIndexOffset + recordCount * 4;

  const stations = [];
  for (let id = 0; id < stationCount; id += 1) {
    const off = HEADER_SIZE + id * STATION_ENTRY_SIZE;
    const nameOff = view.getUint32(off + 8, true);
    const nameLen = view.getUint32(off + 12, true);
    const codeOff = view.getUint32(off + 16, true);
    const codeLen = view.getUint32(off + 20, true);
    const name = buf.subarray(namesOffset + nameOff, namesOffset + nameOff + nameLen).toString('utf8').replace(/\0$/, '');
    const code = buf.subarray(namesOffset + codeOff, namesOffset + codeOff + codeLen).toString('utf8').replace(/\0$/, '');
    stations.push({ id, name, code });
  }

  const rec = (id) => {
    const b = recordsOffset + id * RECORD_SIZE;
    return {
      id,
      stationId: view.getUint32(b + 4, true),
      time: view.getUint32(b + 8, true),
      seq: view.getUint32(b + 12, true),
      stake: view.getFloat32(b + 16, true),
      water: view.getFloat32(b + 20, true),
      gate: view.getFloat32(b + 24, true),
    };
  };
  const stationIndexId = (p) => view.getUint32(stationIndexOffset + p * 4, true);
  const timeIndexId = (p) => view.getUint32(timeIndexOffset + p * 4, true);
  return { dir, stations, recordCount, rec, stationIndexId, timeIndexId, view };
}

function lowerBound(lo, hi, key, keyAt) {
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (keyAt(mid) < key) lo = mid + 1; else hi = mid;
  }
  return lo;
}
function upperBound(lo, hi, key, keyAt) {
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (keyAt(mid) <= key) lo = mid + 1; else hi = mid;
  }
  return lo;
}

function independentQuery(data, q) {
  const n = data.recordCount;
  const hits = [];
  const inStake = (r) =>
    (q.stakeMin === null || r.stake >= q.stakeMin) &&
    (q.stakeMax === null || r.stake <= q.stakeMax);
  const inTime = (r) =>
    (q.timeMin === null || r.time >= q.timeMin) &&
    (q.timeMax === null || r.time <= q.timeMax);

  if (q.stationId !== null) {
    const start = lowerBound(0, n, q.stationId, (p) => data.rec(data.stationIndexId(p)).stationId);
    const end = upperBound(0, n, q.stationId, (p) => data.rec(data.stationIndexId(p)).stationId);
    for (let p = start; p < end; p += 1) {
      const r = data.rec(data.stationIndexId(p));
      if (inTime(r) && inStake(r)) hits.push(r);
    }
    return hits;
  }
  for (let p = 0; p < n; p += 1) {
    const r = data.rec(data.timeIndexId(p));
    if (inTime(r) && inStake(r)) hits.push(r);
  }
  return hits;
}

function readExpected(dir) {
  const b = readFileSync(join(dir, 'expected.bin'));
  const view = new DataView(b.buffer, b.byteOffset, b.byteLength);
  const count = view.getUint32(4, true);
  let off = 8;
  const groups = [];
  for (let i = 0; i < count; i += 1) {
    const len = view.getUint32(off, true);
    off += 16;
    const ids = [];
    for (let j = 0; j < len; j += 1) {
      ids.push({ id: view.getUint32(off, true), stationId: view.getUint32(off + 4, true),
        time: view.getUint32(off + 8, true), seq: view.getUint32(off + 12, true) });
      off += 16;
    }
    groups.push(ids);
  }
  return groups;
}

let failures = 0;
for (const dataset of ['200k', '600k']) {
  const data = load(dataset);
  const queries = JSON.parse(readFileSync(join(data.dir, 'queries.json'), 'utf8'));
  const expectedGroups = readExpected(data.dir);
  console.log(`\n[${dataset}] ${data.recordCount.toLocaleString()} 条记录，${queries.length} 条清单查询`);
  queries.forEach((q, i) => {
    const got = independentQuery(data, q);
    const want = expectedGroups[i];
    let ok = got.length === want.length;
    if (ok) {
      for (let k = 0; k < got.length; k += 1) {
        if (got[k].id !== want[k].id || got[k].seq !== want[k].seq || got[k].stationId !== want[k].stationId) {
          ok = false; break;
        }
      }
    }
    if (!ok) {
      failures += 1;
      console.error(`  ✗ ${q.id}: 实得 ${got.length}，期望 ${want.length}`);
    } else {
      console.log(`  ✓ ${q.id}: ${got.length} 条，顺序一致`);
    }
  });
  // 重复上报完整性：同一 (stationId,time) 分组内 seq 必须从 0 连续且无缺失。
  const groups = new Map();
  for (let id = 0; id < data.recordCount; id += 1) {
    const r = data.rec(id);
    const key = `${r.stationId}:${r.time}`;
    if (!groups.has(key)) groups.set(key, []);
    groups.get(key).push(r.seq);
  }
  for (const seqs of groups.values()) {
    if (seqs.length <= 1) continue;
    seqs.sort((a, b) => a - b);
    for (let k = 0; k < seqs.length; k += 1) {
      if (seqs[k] !== k) failures += 1;
    }
  }
}
console.log(failures === 0 ? '\n全部查询命中与顺序零错配。' : `\n发现 ${failures} 处错配。`);
process.exit(failures === 0 ? 0 : 1);
