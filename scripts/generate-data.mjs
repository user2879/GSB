// 生成本地静态监测记录（紧凑二进制）、查询清单与期望命中。
// 用法：node scripts/generate-data.mjs
import { mkdirSync, writeFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const OUT = join(ROOT, 'public', 'data');

const HEADER_SIZE = 64;
const STATION_ENTRY_SIZE = 32;
const RECORD_SIZE = 28;
const MAGIC = 0x444b4644;
const VERSION = 1;

// 固定基准：2024-06-01 00:00:00 UTC+8
const TZ_OFFSET = 8 * 3600;
const BASE_TIME = Math.floor(Date.UTC(2024, 5, 1, 0, 0, 0) / 1000) - TZ_OFFSET;
const SPAN_DAYS = 100;
const SPAN = SPAN_DAYS * 86400;

// 确定性空窗：[start, end]（含端点）内对应站点不生成随机记录。
const EMPTY_WINDOWS = [
  { stationIdx: 0, start: 60 * 86400, end: 60 * 86400 + 86399 },
];

function inEmptyWindow(stationId, time) {
  return EMPTY_WINDOWS.some(
    (w) => w.stationIdx === stationId && time >= BASE_TIME + w.start && time <= BASE_TIME + w.end,
  );
}

const STATION_NAMES = [
  '北闸 3 号站', '东堤 一号 闸', '南 门 防洪闸', '西湾闸站', '中央排涝闸',
  '临江 7 号站', '河口闸 站', '青山防洪闸', '白鹭洲 闸站', '金牛 闸',
  '东风闸站 2', '跃进 一号闸', '团结 防洪闸 站', '丰收闸', '红旗 9 号 闸',
  '阳光排涝站', '月湖闸站', '星辰 防洪闸', '长江 堤 闸', '黄河湾闸',
  '珠江口 闸站', '淮河 3 号', '松花江闸', '钱塘 防洪 闸站',
];

function mulberry32(seed) {
  let a = seed >>> 0;
  return function rand() {
    a |= 0;
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

class BinaryWriter {
  constructor(size) {
    this.buf = new ArrayBuffer(size);
    this.view = new DataView(this.buf);
    this.bytes = new Uint8Array(this.buf);
    this.offset = 0;
  }
  get position() { return this.offset; }
  u32(v) { this.view.setUint32(this.offset, v >>> 0, true); this.offset += 4; }
  f32(v) { this.view.setFloat32(this.offset, v, true); this.offset += 4; }
  raw(bytes, at) { this.bytes.set(bytes, at); }
}

function buildStations(rand) {
  return STATION_NAMES.map((name, id) => {
    const stakeCount = 2 + Math.floor(rand() * 3); // 2..4 个桩号点
    const base = 500 + id * 317 + Math.floor(rand() * 200);
    const stakes = Array.from({ length: stakeCount }, (_, i) => {
      const rounded = Math.round((base + i * (180 + rand() * 260)) * 100) / 100;
      // 桩号在数据文件中以 Float32 存储，站点元数据与查询清单必须使用同一精度。
      return Math.fround(rounded);
    });
    return {
      id,
      code: `Z${String(id + 1).padStart(3, '0')}`,
      name,
      stakes,
      stakeMin: stakes[0],
      stakeMax: stakes[stakes.length - 1],
    };
  });
}

// gateMode：'random'（约 12% 缺失）| 'missing'（强制缺失）| 'present'（强制有值）。
function makeRecord(station, time, seq, stake, rand, gateMode = 'random') {
  const water = Math.round((28 + rand() * 6 + Math.sin(time / 86400) * 1.2) * 100) / 100;
  const isMissing = gateMode === 'missing' || (gateMode === 'random' && rand() < 0.12);
  const gate = isMissing ? NaN : Math.round(rand() * 4.5 * 100) / 100;
  return { stationId: station.id, time, seq, stake, water, gate };
}

function generateRecords(stations, targetCount, seed) {
  const rand = mulberry32(seed);
  // 先用校准轮估算重复上报膨胀率，再反解基础上报数，使总量落入目标区间。
  const probe = mulberry32((seed ^ 0x55aa55aa) >>> 0);
  let extra = 0;
  const probeBase = 2000;
  for (let i = 0; i < probeBase * stations.length; i += 1) {
    if (probe() < 0.05) extra += 1 + Math.floor(probe() * 2);
  }
  const growth = extra / (probeBase * stations.length);
  const edgeExtra = 11;
  const basePerStation = Math.max(
    1,
    Math.floor((targetCount - edgeExtra) / stations.length / (1 + growth)),
  );
  const records = [];
  for (const station of stations) {
    for (let i = 0; i < basePerStation; i += 1) {
      let time = BASE_TIME + Math.floor(rand() * SPAN);
      // 保留空窗：落在保留窗口的随机时刻整体后移一天，保证窗口内零记录。
      if (inEmptyWindow(station.id, time)) {
        time = BASE_TIME + ((time - BASE_TIME + 86400) % SPAN);
      }
      const stake = station.stakes[Math.floor(rand() * station.stakes.length)];
      const seq = 0;
      records.push(makeRecord(station, time, seq, stake, rand));
      // 同秒重复上报：约 5% 的基础记录再产生 1~2 条同秒上报，全部保留。
      if (rand() < 0.05) {
        const dupes = 1 + Math.floor(rand() * 2);
        for (let d = 1; d <= dupes; d += 1) {
          records.push(makeRecord(station, time, d, stake, rand));
        }
      }
    }
  }
  injectEdgeCases(stations, records, rand);
  return records;
}

function injectEdgeCases(stations, records, rand) {
  const s0 = stations[0]; // 名称含空格的「北闸 3 号站」
  const s1 = stations[1];
  const mid = stations[Math.floor(stations.length / 2)];
  // 1. 桩号恰好落在端点：使用该站最小/最大桩号。
  const t1 = BASE_TIME + 10 * 86400 + 3600;
  records.push(makeRecord(s0, t1, 0, s0.stakeMin, rand));
  records.push(makeRecord(s0, t1, 0, s0.stakeMax, rand));
  // 2. 时间窗边界秒（起、止各一条）。
  const tStart = BASE_TIME + 20 * 86400;
  const tEnd = BASE_TIME + 20 * 86400 + 7200;
  records.push(makeRecord(s1, tStart, 0, s1.stakes[0], rand));
  records.push(makeRecord(s1, tEnd, 0, s1.stakes[s1.stakes.length - 1], rand));
  // 3. 同秒三连报，且其中一条缺开度。
  const tDup = BASE_TIME + 33 * 86400 + 500;
  records.push(makeRecord(mid, tDup, 0, mid.stakes[0], rand, 'present'));
  records.push(makeRecord(mid, tDup, 1, mid.stakes[0], rand, 'missing'));
  records.push(makeRecord(mid, tDup, 2, mid.stakes[0], rand, 'present'));
  // 4. 缺开度记录散布在固定站点固定时刻，供清单精确命中。
  const tMiss = BASE_TIME + 44 * 86400 + 77;
  records.push(makeRecord(s0, tMiss, 0, s0.stakes[0], rand, 'missing'));
  // 5. 保证空窗：s0 在保留窗口内不生成任何随机记录（见 EMPTY_WINDOWS），
  //    再在窗口两侧各放一条记录形成对照，空窗结论与覆盖范围说明同时成立。
  records.push(makeRecord(s0, BASE_TIME + 59 * 86400 + 86399, 0, s0.stakes[0], rand));
  records.push(makeRecord(s0, BASE_TIME + 61 * 86400, 0, s0.stakes[0], rand));
}

function renumberSequences(records) {
  // 同一站点同一秒的多次上报必须全部保留，seq 按该秒内上报先后从 0 连续编号。
  // 随机时刻碰撞产生的独立上报也纳入同一组，按原始插入顺序稳定归属。
  const groups = new Map();
  records.forEach((r, index) => {
    const key = `${r.stationId}:${r.time}`;
    if (!groups.has(key)) groups.set(key, []);
    groups.get(key).push({ r, index });
  });
  for (const members of groups.values()) {
    if (members.length === 1) {
      members[0].r.seq = 0;
      continue;
    }
    members.sort((a, b) => a.r.seq - b.r.seq || a.index - b.index);
    members.forEach((m, seq) => { m.r.seq = seq; });
  }
}

function sortAndAssign(records) {
  renumberSequences(records);
  // 规范呈现顺序：观测时刻 → 同秒上报先后 seq → 站点编号。
  records.sort((a, b) =>
    a.time - b.time || a.seq - b.seq || a.stationId - b.stationId);
  // 排序后 id 即记录在文件中的物理槽位，索引存储的就是该槽位。
  records.forEach((r, id) => { r.id = id; });
  return records;
}

function writeDataset(dataset, stations, records) {
  const namesBytes = [];
  const stationEntries = stations.map((s) => {
    const nameBytes = Buffer.from(s.name, 'utf8');
    const codeBytes = Buffer.from(s.code, 'utf8');
    // 长度仅统计有效字节，0x00 终止符不计入；name 与 code 偏移分别记录。
    const nameOff = namesBytes.length;
    namesBytes.push(...nameBytes, 0);
    const codeOff = namesBytes.length;
    namesBytes.push(...codeBytes, 0);
    return {
      s,
      nameOff,
      nameLen: nameBytes.length,
      codeOff,
      codeLen: codeBytes.length,
    };
  });
  const namesBlob = Buffer.from(namesBytes);
  const stationCount = stations.length;
  const recordCount = records.length;
  const namesOffset = HEADER_SIZE + stationCount * STATION_ENTRY_SIZE;
  const recordsOffset = namesOffset + namesBlob.length;
  const stationIndexOffset = recordsOffset + recordCount * RECORD_SIZE;
  const timeIndexOffset = stationIndexOffset + recordCount * 4;
  const totalSize = timeIndexOffset + recordCount * 4;
  const w = new BinaryWriter(totalSize);

  // header
  w.u32(MAGIC); w.u32(VERSION);
  w.u32(stationCount); w.u32(recordCount);
  w.u32(records[0].time); w.u32(records[records.length - 1].time);
  w.u32(namesBlob.length);
  // 保留字段补齐到 64 字节（共 16 个 u32）。
  for (let i = 0; i < 9; i += 1) w.u32(0);
  // station entries（32 字节）：id|reserved|nameOff|nameLen|codeOff|codeLen|stakeMin|stakeMax
  for (const e of stationEntries) {
    w.u32(e.s.id);
    w.u32(0);
    w.u32(e.nameOff);
    w.u32(e.nameLen);
    w.u32(e.codeOff);
    w.u32(e.codeLen);
    w.f32(e.s.stakeMin);
    w.f32(e.s.stakeMax);
  }
  w.raw(namesBlob, namesOffset);
  // records
  for (const r of records) {
    w.offset = recordsOffset + r.id * RECORD_SIZE;
    w.u32(r.id); w.u32(r.stationId); w.u32(r.time); w.u32(r.seq);
    w.f32(r.stake); w.f32(r.water); w.f32(r.gate);
  }
  // station index: 按 (stationId,time,seq)
  const stationOrder = records
    .slice()
    .sort((a, b) =>
      a.stationId - b.stationId || a.time - b.time || a.seq - b.seq || a.id - b.id)
    .map((r) => r.id);
  // time index: 按 (time,seq,stationId) —— records 已按该序排列。
  const timeOrder = records.map((r) => r.id);
  stationOrder.forEach((id, i) => w.view.setUint32(stationIndexOffset + i * 4, id, true));
  timeOrder.forEach((id, i) => w.view.setUint32(timeIndexOffset + i * 4, id, true));

  const dir = join(OUT, dataset);
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'records.dfkd'), Buffer.from(w.buf));
  writeFileSync(join(dir, 'meta.json'), JSON.stringify({
    dataset,
    version: VERSION,
    stationCount,
    recordCount,
    byteLength: totalSize,
    timeMin: records[0].time,
    timeMax: records[records.length - 1].time,
  }, null, 2));
  return { totalSize, stationIndexOffset, timeIndexOffset };
}

function applyFilter(records, q) {
  return records.filter((r) => {
    if (q.stationId !== null && r.stationId !== q.stationId) return false;
    if (q.stakeMin !== null && r.stake < q.stakeMin) return false;
    if (q.stakeMax !== null && r.stake > q.stakeMax) return false;
    if (q.timeMin !== null && r.time < q.timeMin) return false;
    if (q.timeMax !== null && r.time > q.timeMax) return false;
    return true;
  });
}

function buildQueries(stations) {
  const s0 = stations[0];
  const s1 = stations[1];
  const mid = stations[Math.floor(stations.length / 2)];
  const t = (day, sec = 0) => BASE_TIME + day * 86400 + sec;
  return [
    { id: 'Q01-endpoint-stake', desc: '桩号闭区间端点必须命中',
      stationId: s0.id, stakeMin: s0.stakeMin, stakeMax: s0.stakeMax, timeMin: null, timeMax: null },
    { id: 'Q02-time-boundary', desc: '时间窗起止秒均为闭区间',
      stationId: s1.id, stakeMin: null, stakeMax: null, timeMin: t(20), timeMax: t(20) + 7200 },
    { id: 'Q03-dup-same-second', desc: '同秒重复上报全部保留并按 seq 归属',
      stationId: mid.id, stakeMin: null, stakeMax: null, timeMin: t(33) + 500, timeMax: t(33) + 500 },
    { id: 'Q04-missing-gate', desc: '缺闸门开度记录照常命中并标明缺失',
      stationId: s0.id, stakeMin: null, stakeMax: null, timeMin: t(44) + 77, timeMax: t(44) + 77 },
    { id: 'Q05-empty-window', desc: '覆盖范围内时间窗无记录，返回明确无命中',
      stationId: s0.id, stakeMin: null, stakeMax: null, timeMin: t(60), timeMax: t(60) + 86399 },
    { id: 'Q06-multibyte-space-name', desc: '含空格多字节站名字面匹配 + 时间窗',
      stationId: s0.id, stakeMin: null, stakeMax: null, timeMin: t(9), timeMax: t(11) },
    { id: 'Q07-combined', desc: '站名+桩号+时间窗三条件组合',
      stationId: s1.id, stakeMin: s1.stakeMin, stakeMax: s1.stakeMax, timeMin: t(19), timeMax: t(21) },
    { id: 'Q08-no-station-time-only', desc: '仅时间窗跨站查询',
      stationId: null, stakeMin: null, stakeMax: null, timeMin: t(50), timeMax: t(50) + 3599 },
    { id: 'Q09-stake-only', desc: '仅桩号闭区间跨站查询',
      stationId: null, stakeMin: 1000, stakeMax: 4000, timeMin: null, timeMax: null },
    { id: 'Q10-no-filter', desc: '无条件查询命中全量（分页呈现）',
      stationId: null, stakeMin: null, stakeMax: null, timeMin: null, timeMax: null },
    { id: 'Q11-out-of-coverage-time', desc: '时间窗位于索引覆盖范围之外',
      stationId: s0.id, stakeMin: null, stakeMax: null, timeMin: t(SPAN_DAYS + 5), timeMax: t(SPAN_DAYS + 6) },
    { id: 'Q12-narrow-stake-window', desc: '窄桩号区间+窄时间窗',
      stationId: mid.id, stakeMin: mid.stakes[0], stakeMax: mid.stakes[0], timeMin: t(30), timeMax: t(40) },
    { id: 'Q13-wide-time-large-hits', desc: '宽时间窗大命中量，验证分页与内存',
      stationId: null, stakeMin: null, stakeMax: null, timeMin: t(10), timeMax: t(90) },
    { id: 'Q14-other-station-isolation', desc: '邻站在同秒重复窗口内零命中，重复上报不得错归站点',
      stationId: s1.id, stakeMin: null, stakeMax: null, timeMin: t(33) + 500, timeMax: t(33) + 500 },
  ];
}

function writeQueriesAndExpected(dataset, stations, records) {
  const queries = buildQueries(stations);
  const dir = join(OUT, dataset);
  const enriched = queries.map((q) => {
    const hits = applyFilter(records, q);
    return {
      id: q.id,
      desc: q.desc,
      station: q.stationId === null ? null : stations[q.stationId].name,
      stationId: q.stationId,
      stakeMin: q.stakeMin,
      stakeMax: q.stakeMax,
      timeMin: q.timeMin,
      timeMax: q.timeMax,
      expectedCount: hits.length,
    };
  });
  writeFileSync(join(dir, 'queries.json'), JSON.stringify(enriched, null, 2));

  // 期望命中序列：每条 16 字节（u32 recordId, u32 stationId, u32 time, u32 seq）。
  // records 已按 (time,seq,stationId) 排序；含站点筛选时规范顺序与之一致。
  const totalHits = enriched.reduce((sum, q) => sum + q.expectedCount, 0);
  const expBuf = new ArrayBuffer(8 + enriched.length * 16 + totalHits * 16);
  const view = new DataView(expBuf);
  view.setUint32(0, 0x45585044, true); // 'DPXE'
  view.setUint32(4, enriched.length, true);
  let off = 8;
  for (const q of enriched) {
    const hits = applyFilter(records, q);
    view.setUint32(off, hits.length, true);
    view.setUint32(off + 4, q.stationId ?? 0xffffffff, true);
    view.setUint32(off + 8, q.timeMin ?? 0, true);
    view.setUint32(off + 12, q.timeMax ?? 0, true);
    off += 16;
    for (const r of hits) {
      view.setUint32(off, r.id, true);
      view.setUint32(off + 4, r.stationId, true);
      view.setUint32(off + 8, r.time, true);
      view.setUint32(off + 12, r.seq, true);
      off += 16;
    }
  }
  writeFileSync(join(dir, 'expected.bin'), Buffer.from(expBuf));
}

function main() {
  for (const [dataset, target, seed] of [['200k', 200000, 20240601], ['600k', 600000, 20240930]]) {
    const rand = mulberry32(seed);
    const stations = buildStations(rand);
    const records = generateRecords(stations, target, seed ^ 0x9e3779b9);
    sortAndAssign(records);
    const lower = Math.floor(target * 0.995);
    const upper = Math.ceil(target * 1.01);
    if (records.length < lower || records.length > upper) {
      throw new Error(`${dataset} 记录数 ${records.length} 超出目标区间 [${lower}, ${upper}]`);
    }
    const info = writeDataset(dataset, stations, records);
    writeQueriesAndExpected(dataset, stations, records);
    console.log(
      `${dataset}: ${records.length.toLocaleString()} 条, ${(info.totalSize / 1048576).toFixed(2)} MiB`,
    );
  }
}

main();
