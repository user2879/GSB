import { mkdir, writeFile, stat } from 'node:fs/promises';
import { join } from 'node:path';

const root = new URL('..', import.meta.url).pathname;
const dataDir = join(root, 'data');
await mkdir(dataDir, { recursive: true });

const TARGET = 396 * 1024;
const measureText = [
  'S: G4 A4 B4 C#5 D5 C#5 B4 A4 G4 F#4 E4 D4 |',
  'A: E4 F#4 G4 A4 B4 A4 G4 F#4 E4 D4 C#4 B3 |',
  'T: C4 D4 E4 F#4 G4 F#4 E4 D4 C4 B3 A3 G3 |',
  'B: G2 A2 B2 C#3 D3 C#3 B2 A2 G2 F#2 E2 D2 |',
];

let text = '# 中级班合奏课 · 整段合奏谱（400 KiB 回归语料）\n\n';
let phraseIndex = 0;
let measure = 1;
const phraseStarts = [];

while (Buffer.byteLength(text, 'utf8') < TARGET) {
  const ordinal = phraseIndex + 1;
  const id = ordinal === 1 ? 'phrase-a'
    : ordinal === 2 ? 'phrase-b'
      : ordinal === 3 ? 'phrase-c'
        : `long-${ordinal}`;
  const title = ordinal === 1 ? '主题呈示'
    : ordinal === 2 ? '对答发展'
      : ordinal === 3 ? '合奏收束'
        : `合奏乐句 ${ordinal}`;
  const start = measure;
  const end = measure + 7;
  phraseStarts.push({ id, title, startMeasure: start, endMeasure: end });

  text += `@@phrase id=${id} title="${title}" start="起 · ${ordinal}" end="止 · ${ordinal}"\n`;

  if (ordinal === 41) {
    let single = '';
    for (let local = 0; local < 640; local += 1) {
      const current = measure + local;
      single += `[${current}] S: C5 B4 A4 G4 F#4 E4 D4 C#4 | A: E4 F#4 G4 A4 B4 A4 G4 F#4 | `;
    }
    text += `${single.trim()}\n\n`;
    measure += 640;
  } else {
    for (let local = 0; local < 8; local += 1) {
      const current = measure + local;
      const voice = measureText[local % measureText.length];
      text += `[${current}] ${voice}\n`;
      if (local % 3 === 1) text += `[${current}] ${measureText[(local + 2) % measureText.length]}\n`;
    }
    measure += 8;
  }

  if (ordinal % 17 === 0) {
    text += '~ S: continuation tied from the phrase start\n\n';
  }
  text += '\n';
  phraseIndex += 1;
}

// Keep the generated corpus close to the stated 400 KiB upper bound.
const bytes = Buffer.byteLength(text, 'utf8');
if (bytes < TARGET) {
  text += ' '.repeat(TARGET - bytes);
}

await writeFile(join(dataDir, 'score-400k.txt'), text, 'utf8');
const longBytes = (await stat(join(dataDir, 'score-400k.txt'))).size;

const shortText = await import('node:fs/promises').then(({ readFile }) =>
  readFile(join(dataDir, 'score-short.txt'), 'utf8'),
);
const segments = {
  generatedAt: new Date().toISOString(),
  short: {
    corpus: '/data/score-short.txt',
    byteSize: Buffer.byteLength(shortText, 'utf8'),
    phraseCount: 3,
    phrases: [
      { id: 'phrase-a', title: '主题呈示', startMeasure: 1, endMeasure: 2, startMarker: '起 · A', endMarker: '止 · A' },
      { id: 'phrase-b', title: '对答发展', startMeasure: 9, endMeasure: 16, startMarker: '起 · B', endMarker: '止 · B' },
      { id: 'phrase-c', title: '合奏收束', startMeasure: 17, endMeasure: 18, startMarker: '起 · C', endMarker: '止 · C' },
    ],
  },
  long: {
    corpus: '/data/score-400k.txt',
    byteSize: longBytes,
    headerPhraseCount: phraseStarts.length,
    note: '第 41 个头部后的 640 小节单行按 32 小节自动切为可增量显示的乐句，小节序号保持原值。',
  },
};

await writeFile(join(dataDir, 'phrase-segments.json'), `${JSON.stringify(segments, null, 2)}\n`, 'utf8');
console.log(`generated score-400k.txt: ${longBytes} bytes, ${phraseStarts.length} explicit headers`);
