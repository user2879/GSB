import { mkdir, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';

const OUT = new URL('../public/data/', import.meta.url);
const SCALES = [70, 240];

const DISTRICT_NAMES = [
  '滨河', '北苑', '西塔', '晨光', '公园东', '松林', '南站', '新华',
  '建材园', '湖畔', '纺织城', '学院路', '西郊', '东港', '果园', '胜利街',
  '新源', '兴安', '光明', '迎宾', '育才', '铁西', '学府', '水源',
];

const SYMBOLS = [
  {
    id: 'S01',
    name: '立管阀门',
    category: '点状',
    relief: 0.42,
    description: '三列盲文点阵，表示可操作立管阀门',
    dots: [[-8, -8], [0, -8], [8, -8], [-8, 0], [0, 0], [8, 0], [-8, 8], [0, 8], [8, 8]],
  },
  {
    id: 'S02',
    name: '一次侧主管',
    category: '线状',
    relief: 0.38,
    description: '双轨连续凸线，表示一次侧供热主管走向',
    dots: [[-9, -5], [-3, -5], [3, -5], [9, -5], [-9, 5], [-3, 5], [3, 5], [9, 5]],
  },
  {
    id: 'S03',
    name: '换热站边界',
    category: '面状',
    relief: 0.31,
    description: '交错圆点填充，表示换热站服务范围',
    dots: [[-8, -8], [0, -8], [8, -8], [-4, 0], [4, 0], [-8, 8], [0, 8], [8, 8]],
  },
  {
    id: 'S04',
    name: '楼栋接入点',
    category: '点状',
    relief: 0.46,
    description: '六点梅花阵，表示楼栋热力入口',
    dots: [[0, -9], [-8, -3], [8, -3], [-6, 7], [6, 7], [0, 0]],
  },
  {
    id: 'S05',
    name: '备用泄水阀',
    category: '点状',
    relief: 0.35,
    description: '当前图幅符号集中保留、但首屏未被引用的定义',
    dots: [[-7, -7], [7, -7], [0, 0], [-7, 7], [7, 7]],
  },
];

const BRAILLE_GLYPHS = '⠁⠃⠉⠙⠑⠋⠛⠓⠊⠚⠅⠇⠍⠝⠕⠏⠟⠗⠎⠞⠥⠧⠺⠭⠽⠵';
const SPECIAL = {
  emptyBraille: 'H012',
  singlePoint: 'H024',
  missingSymbol: 'H036',
};

function mulberry32(seed) {
  let value = seed >>> 0;
  return () => {
    value += 0x6d2b79f5;
    let result = value;
    result = Math.imul(result ^ (result >>> 15), result | 1);
    result ^= result + Math.imul(result ^ (result >>> 7), result | 61);
    return ((result ^ (result >>> 14)) >>> 0) / 4294967296;
  };
}

function round(value) {
  return Math.round(value * 10) / 10;
}

function sheetId(index) {
  return `H${String(index).padStart(3, '0')}`;
}

function makeOutline(index) {
  if (sheetId(index) === SPECIAL.singlePoint) {
    return [[400, 260]];
  }
  const random = mulberry32(1907 + index * 7919);
  const rawPoints = [];
  const count = 14;
  for (let i = 0; i < count; i += 1) {
    const angle = (i / count) * Math.PI * 2;
    const jitter = 0.88 + random() * 0.16;
    const x = 400 + Math.cos(angle) * (252 * jitter) + (random() - 0.5) * 14;
    const y = 260 + Math.sin(angle) * (168 * jitter) + (random() - 0.5) * 10;
    rawPoints.push([x, y]);
  }
  const xs = rawPoints.map(([x]) => x);
  const ys = rawPoints.map(([, y]) => y);
  const minX = Math.min(...xs);
  const maxX = Math.max(...xs);
  const minY = Math.min(...ys);
  const maxY = Math.max(...ys);
  return rawPoints.map(([x, y]) => [
    round(148 + ((x - minX) / (maxX - minX)) * 504),
    round(92 + ((y - minY) / (maxY - minY)) * 336),
  ]);
}

function makeBraille(index, sheetIdValue) {
  if (sheetIdValue === SPECIAL.emptyBraille) return [];
  const random = mulberry32(3109 + index * 131);
  let text = '';
  for (let i = 0; i < 7; i += 1) {
    text += BRAILLE_GLYPHS[Math.floor(random() * BRAILLE_GLYPHS.length)];
  }
  return [
    {
      id: `B${String(index).padStart(3, '0')}`,
      regionId: `R${String(index).padStart(3, '0')}`,
      text,
      label: `${DISTRICT_NAMES[(index - 1) % DISTRICT_NAMES.length]}供热区`,
      x: 400,
      y: 398,
    },
  ];
}

function makePlacements(index, sheetIdValue) {
  const missing = sheetIdValue === SPECIAL.missingSymbol;
  return [
    { id: `${sheetIdValue}-P01`, symbolRef: 'S01', kind: 'point', point: [244, 154] },
    { id: `${sheetIdValue}-P02`, symbolRef: 'S02', kind: 'point', point: [552, 158] },
    { id: `${sheetIdValue}-P03`, symbolRef: 'S03', kind: 'point', point: [252, 354] },
    {
      id: `${sheetIdValue}-P04`,
      symbolRef: missing ? 'S99' : 'S04',
      kind: 'point',
      point: [548, 350],
    },
    { id: `${sheetIdValue}-L01`, symbolRef: 'S02', kind: 'line', points: [[204, 218], [364, 206]] },
    { id: `${sheetIdValue}-L02`, symbolRef: 'S03', kind: 'line', points: [[436, 210], [596, 222]] },
    { id: `${sheetIdValue}-L03`, symbolRef: 'S04', kind: 'line', points: [[215, 306], [358, 325]] },
    { id: `${sheetIdValue}-L04`, symbolRef: 'S01', kind: 'line', points: [[442, 318], [585, 300]] },
    {
      id: `${sheetIdValue}-A01`,
      symbolRef: 'S01',
      kind: 'area',
      points: [[292, 236], [354, 239], [350, 274], [286, 270]],
    },
    {
      id: `${sheetIdValue}-A02`,
      symbolRef: 'S02',
      kind: 'area',
      points: [[446, 239], [508, 236], [514, 270], [450, 274]],
    },
    {
      id: `${sheetIdValue}-A03`,
      symbolRef: 'S03',
      kind: 'area',
      points: [[299, 279], [354, 283], [350, 314], [295, 309]],
    },
    {
      id: `${sheetIdValue}-A04`,
      symbolRef: 'S04',
      kind: 'area',
      points: [[449, 283], [505, 279], [509, 309], [454, 314]],
    },
  ];
}

function stateFor(id) {
  if (id === SPECIAL.emptyBraille) return 'empty-braille';
  if (id === SPECIAL.singlePoint) return 'single-point';
  if (id === SPECIAL.missingSymbol) return 'missing-symbol';
  return 'normal';
}

function makeSheet(index) {
  const id = sheetId(index);
  const name = DISTRICT_NAMES[(index - 1) % DISTRICT_NAMES.length];
  const outlinePoints = makeOutline(index);
  const braille = makeBraille(index, id);
  const placements = makePlacements(index, id);
  const referenced = [...new Set(placements.map((item) => item.symbolRef))];
  return {
    id,
    title: `${name}供热图幅`,
    scale: index,
    state: stateFor(id),
    canvas: { width: 800, height: 520 },
    region: {
      id: `R${String(index).padStart(3, '0')}`,
      name: `${name}供热区`,
      outline: outlinePoints,
    },
    braille,
    symbolSet: SYMBOLS.map((symbol) => symbol.id),
    referencedSymbols: referenced.filter((ref) => ref !== 'S99'),
    placements,
  };
}

function manifestFor(sheets, scale) {
  return {
    version: 1,
    scale,
    generatedBy: 'scripts/generate-data.mjs',
    defaultSheet: 'H001',
    special: SPECIAL,
    symbols: SYMBOLS.map(({ id, name, category }) => ({ id, name, category })),
    sheets: sheets.map((sheet) => ({
      id: sheet.id,
      title: sheet.title,
      state: sheet.state,
      referenced: sheet.referencedSymbols.length,
    })),
  };
}

async function writeJson(path, value, pretty = false) {
  const text = pretty ? `${JSON.stringify(value, null, 2)}\n` : JSON.stringify(value);
  await writeFile(path, text);
}

const allSheets = [];
for (let index = 1; index <= 240; index += 1) {
  allSheets.push(makeSheet(index));
}

await rm(OUT, { recursive: true, force: true });
await mkdir(join(OUT.pathname, 'sheets'), { recursive: true });
await mkdir(join(OUT.pathname, 'symbols'), { recursive: true });

for (const symbol of SYMBOLS) {
  await writeJson(join(OUT.pathname, 'symbols', `${symbol.id}.json`), symbol);
}

for (const sheet of allSheets) {
  const sheetDir = join(OUT.pathname, 'sheets', sheet.id);
  await mkdir(join(sheetDir, 'symbols'), { recursive: true });
  await writeJson(join(sheetDir, 'index.json'), {
    id: sheet.id,
    title: sheet.title,
    scale: sheet.scale,
    state: sheet.state,
    canvas: sheet.canvas,
    region: sheet.region,
    braille: sheet.braille,
    symbolSet: sheet.symbolSet,
    referencedSymbols: sheet.referencedSymbols,
    placements: sheet.placements,
  });
  for (const symbol of SYMBOLS) {
    await writeJson(join(sheetDir, 'symbols', `${symbol.id}.json`), symbol);
  }
}

const fullManifest = manifestFor(allSheets, 240);
await writeJson(join(OUT.pathname, 'manifest.json'), fullManifest, true);
await writeJson(join(OUT.pathname, 'manifest-240.json'), fullManifest);
await writeJson(join(OUT.pathname, 'manifest-70.json'), manifestFor(allSheets.slice(0, 70), 70));
await writeJson(join(OUT.pathname, 'special-sheets.json'), {
  normal: 'H001',
  ...Object.fromEntries(Object.entries(SPECIAL).map(([key, id]) => [key, id])),
});

const totalBytes = JSON.stringify(fullManifest).length;
console.log(`generated ${allSheets.length} sheets, ${SYMBOLS.length} symbols/sheet, manifest ${totalBytes} bytes`);
