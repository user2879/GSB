import { readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { parsePhrases, toSegmentFile } from '../src/parser';

const root = process.cwd();
const shortName = 'score-short.txt';
const longName = 'score-400k.txt';
const shortText = await readFile(join(root, 'data', shortName), 'utf8');
const longText = await readFile(join(root, 'data', longName), 'utf8');
const payload = {
  generatedAt: new Date().toISOString(),
  short: toSegmentFile(`/data/${shortName}`, shortText, parsePhrases(shortText)),
  long: toSegmentFile(`/data/${longName}`, longText, parsePhrases(longText)),
};
await writeFile(join(root, 'data', 'phrase-segments.json'), `${JSON.stringify(payload, null, 2)}\n`, 'utf8');
console.log(`segments: short=${payload.short.phrases.length}, long=${payload.long.phrases.length}`);
