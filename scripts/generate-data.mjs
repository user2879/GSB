import { mkdir, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const outFile = join(root, 'public', 'data', 'nursery.json');

function mulberry32(seed) {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let value = state;
    value = Math.imul(value ^ (value >>> 15), value | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 4294967296;
  };
}

const random = mulberry32(20261211);

const healthScale = [
  { code: 'H1', name: '优', color: '#55e68b', range: '0.0–1.2', hint: '水色稳定' },
  { code: 'H2', name: '良', color: '#9bdd63', range: '1.2–2.2', hint: '轻微波动' },
  { code: 'H3', name: '关注', color: '#f0d35d', range: '2.2–3.2', hint: '需继续观察' },
  { code: 'H4', name: '预警', color: '#f3a34f', range: '3.2–4.2', hint: '建议复核' },
  { code: 'H5', name: '异常', color: '#e9695e', range: '4.2–5.0', hint: '优先处置' },
];

const periods = [
  { id: 'T01', code: 'T-01', name: '12月10日 06:00 早班首巡', dateTime: '2026-12-10T06:00:00+08:00', shift: '早班' },
  { id: 'T02', code: 'T-02', name: '12月10日 09:00 上午复查', dateTime: '2026-12-10T09:00:00+08:00', shift: '早班' },
  { id: 'T03', code: 'T-03', name: '12月10日 12:00 午间巡查', dateTime: '2026-12-10T12:00:00+08:00', shift: '中班' },
  { id: 'T04', code: 'T-04', name: '12月10日 15:00 下午复查', dateTime: '2026-12-10T15:00:00+08:00', shift: '中班' },
  { id: 'T05', code: 'T-05', name: '12月10日 18:00 晚班交接', dateTime: '2026-12-10T18:00:00+08:00', shift: '晚班' },
  { id: 'T06', code: 'T-06', name: '12月10日 21:00 夜间巡查', dateTime: '2026-12-10T21:00:00+08:00', shift: '夜班' },
  { id: 'T07', code: 'T-07', name: '12月11日 00:00 交班巡视', dateTime: '2026-12-11T00:00:00+08:00', shift: '夜班' },
].map((period, index) => ({ ...period, sequence: index + 1 }));

const zoneDefs = [
  { id: 'ZA', code: 'Z-A', name: '一号育苗区', prefix: 'A', cols: 4, rows: 4, pondCount: 16 },
  { id: 'ZB', code: 'Z-B', name: '二号育苗区', prefix: 'B', cols: 4, rows: 4, pondCount: 16 },
  { id: 'ZC', code: 'Z-C', name: '三号育苗区', prefix: 'C', cols: 4, rows: 4, pondCount: 16 },
  { id: 'ZD', code: 'Z-D', name: '四号育苗区', prefix: 'D', cols: 4, rows: 4, pondCount: 16 },
  { id: 'ZE', code: 'Z-E', name: '五号育苗区', prefix: 'E', cols: 4, rows: 4, pondCount: 16 },
  { id: 'ZF', code: 'Z-F', name: '隔离观察池区', prefix: 'F', cols: 1, rows: 1, pondCount: 1 },
];

const stageDefs = [
  { code: 'S1', name: '受精卵', image: './assets/symbols/stage-01-egg.svg' },
  { code: 'S2', name: '胚胎期', image: './assets/symbols/stage-02-embryo.svg' },
  { code: 'S3', name: '初孵仔鱼', image: './assets/symbols/stage-03-hatch.svg' },
  { code: 'S4', name: '开口期', image: './assets/symbols/stage-04-open.svg' },
  { code: 'S5', name: '仔鱼期', image: './assets/symbols/stage-05-fry.svg' },
  { code: 'S6', name: '稚鱼期', image: './assets/symbols/stage-06-juvenile.svg' },
  { code: 'S7', name: '变态期', image: null },
];

const stageByCode = new Map(stageDefs.map((stage) => [stage.code, stage]));
const unlistedStageName = '性腺成熟期';

function polygonFor(row, col) {
  return [
    [col + 0.035, row + 0.035],
    [col + 0.965, row + 0.035],
    [col + 0.965, row + 0.965],
    [col + 0.035, row + 0.965],
  ];
}

function sampleLengthFor(index) {
  return 36 + (index % 6) * 12;
}

function round2(value) {
  return Math.round(value * 100) / 100;
}

function makeNormalValues(length, center, index, periodIndex) {
  const values = [];
  for (let hour = 0; hour < length; hour += 1) {
    const wave = Math.sin((hour + index * 1.7 + periodIndex * 0.8) / 5.2) * 0.42;
    const jitter = (random() - 0.5) * 0.72;
    values.push(round2(Math.max(0.04, Math.min(5, center + wave + jitter))));
  }
  return values;
}

const ponds = [];
const zones = [];
let globalIndex = 0;

for (const definition of zoneDefs) {
  const pondIds = [];
  for (let index = 0; index < definition.pondCount; index += 1) {
    const row = Math.floor(index / definition.cols);
    const col = index % definition.cols;
    let stageCode = `S${1 + (globalIndex % 6)}`;
    if (globalIndex % 19 === 5 || definition.id === 'ZF') stageCode = 'S7';
    if (globalIndex % 29 === 11) stageCode = 'SX';
    const stageName = stageCode === 'SX' ? unlistedStageName : stageByCode.get(stageCode)?.name ?? '未登记阶段';
    const id = `${definition.id}-P${String(index + 1).padStart(2, '0')}`;
    const code = `${definition.prefix}-${String(index + 1).padStart(2, '0')}`;
    ponds.push({
      id,
      code,
      zoneId: definition.id,
      row,
      col,
      stageCode,
      stageName,
      polygon: polygonFor(row, col),
    });
    pondIds.push(id);
    globalIndex += 1;
  }
  zones.push({
    id: definition.id,
    code: definition.code,
    name: definition.name,
    cols: definition.cols,
    rows: definition.rows,
    pondIds,
    boundary: [
      [0, 0],
      [definition.cols, 0],
      [definition.cols, definition.rows],
      [0, definition.rows],
    ],
  });
}

const singlePeriodPond = 'ZC-P07';
const allMissingPond = 'ZB-P03';
const normalEdgePond = 'ZE-P16';
const partialGapPonds = new Set(['ZA-P04', 'ZB-P09', 'ZC-P12', 'ZD-P02', 'ZE-P07']);
const constantPonds = new Set(['ZA-P08', 'ZB-P12', 'ZC-P03', 'ZD-P10', 'ZE-P06', 'ZF-P01']);

const samples = [];

ponds.forEach((pond, pondIndex) => {
  periods.forEach((period, periodIndex) => {
    const length = sampleLengthFor(pondIndex);
    const center = 0.8 + (pondIndex % 5) * 0.75 + (periodIndex % 3) * 0.16;
    if (pond.id === singlePeriodPond && period.id !== 'T05') {
      samples.push({
        pondId: pond.id,
        periodId: period.id,
        collected: false,
        values: Array.from({ length }, () => null),
        reason: '该池仅 T-05 时段有样本',
      });
      return;
    }

    if (pond.id === allMissingPond && period.id === 'T02') {
      samples.push({
        pondId: pond.id,
        periodId: period.id,
        collected: false,
        values: Array.from({ length }, () => null),
        reason: '采样器离线，整段缺测',
      });
      return;
    }

    let values;
    if (constantPonds.has(pond.id)) {
      const fixed = round2(1.4 + (pondIndex % 4) * 0.72);
      values = Array.from({ length }, (_, hour) => (hour < Math.max(2, Math.floor(length * 0.06)) ? round2(fixed + 0.5) : fixed));
    } else if (pond.id === normalEdgePond) {
      values = Array.from({ length }, (_, hour) => (hour < 5 ? null : round2(0.35 + (hour % 8) * 0.47)));
    } else {
      values = makeNormalValues(length, center, pondIndex, periodIndex);
    }

    if (partialGapPonds.has(pond.id) && (periodIndex + pondIndex) % 3 === 0) {
      const start = Math.floor(length * 0.34);
      const end = start + Math.max(4, Math.floor(length * 0.14));
      for (let hour = start; hour < Math.min(length, end); hour += 1) values[hour] = null;
    }

    samples.push({
      pondId: pond.id,
      periodId: period.id,
      collected: true,
      values,
    });
  });
});

const data = {
  meta: {
    schema: 'nursery-observation/v1',
    title: '水产育苗观察台',
    generatedAt: '2026-12-11T00:00:00+08:00',
    pondCount: ponds.length,
    zoneCount: zones.length,
    periodCount: periods.length,
    healthScale,
    gridAsset: './assets/grid/pond-grid.svg',
    notes: [
      '每个池每时段 36 至 96 条按小时水色样本。',
      '样本值为空表示缺测；连续同值达到该池样本长度四分之三时标记为恒值。',
      '阶段符号条目无图样时显示阶段名，不显示为等待图样。',
    ],
  },
  zones,
  stages: stageDefs,
  periods,
  ponds,
  samples,
};

await mkdir(dirname(outFile), { recursive: true });
await writeFile(outFile, `${JSON.stringify(data)}\n`, 'utf8');
console.log(`wrote ${outFile}: ${ponds.length} ponds, ${periods.length} periods, ${samples.length} pond-period samples`);
