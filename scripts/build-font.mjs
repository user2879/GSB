#!/usr/bin/env node
import { createHash } from 'node:crypto';
import { existsSync } from 'node:fs';
import { mkdir, mkdtemp, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import process from 'node:process';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(scriptDir, '..');
const outputDir = path.join(root, 'src', 'assets', 'fonts');
const outputFile = path.join(outputDir, 'atlas-ui.woff2');
const reportFile = path.join(root, 'artifacts', 'font-build.json');
const sourceCandidates = [
  path.join(root, 'data', 'volumes.source.json'),
  path.join(root, 'data', 'volumes.json'),
  path.join(root, 'data', 'volumes.source.jsonl'),
];
const fontCandidates = [
  process.env.CJK_FONT,
  '/home/zsl/.local/share/fonts/wqy-microhei.ttc',
  '/usr/share/fonts/truetype/wqy/wqy-microhei.ttc',
  '/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc',
  '/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc',
].filter(Boolean);

async function collectVocabulary() {
  const chars = new Set();
  for (const file of [path.join(root, 'index.html'), path.join(root, 'src', 'main.ts'), path.join(root, 'src', 'style.css')]) {
    if (!existsSync(file)) continue;
    for (const character of await readFile(file, 'utf8')) {
      if (!/\s/.test(character)) chars.add(character);
    }
  }
  const sourceFile = sourceCandidates.find((candidate) => existsSync(candidate));
  if (sourceFile) {
    for (const character of await readFile(sourceFile, 'utf8')) {
      if (!/\s/.test(character)) chars.add(character);
    }
  }
  for (const character of 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-–—·，。；：！？（）《》“”‘’、%/') {
    chars.add(character);
  }
  return [...chars].sort().join('');
}

async function main() {
  await mkdir(outputDir, { recursive: true });
  const vocabulary = await collectVocabulary();
  const sourceFont = fontCandidates.find((candidate) => existsSync(candidate));
  const report = {
    generatedAt: new Date().toISOString(),
    characterCount: [...vocabulary].length,
    vocabularySha256: createHash('sha256').update(vocabulary).digest('hex'),
    sourceFont: sourceFont ? path.basename(sourceFont) : null,
    outputFile: path.relative(root, outputFile),
    skipped: false,
  };

  if (!sourceFont) {
    report.skipped = true;
    report.reason = 'No local CJK font available; keeping the existing checked-in subset.';
  } else {
    const temporaryDirectory = await mkdtemp(path.join(tmpdir(), 'atlas-font-'));
    const textFile = path.join(temporaryDirectory, 'vocabulary.txt');
    try {
      await writeFile(textFile, vocabulary);
      const result = spawnSync('pyftsubset', [
        sourceFont,
        '--font-number=0',
        `--text-file=${textFile}`,
        `--output-file=${outputFile}`,
        '--flavor=woff2',
        '--layout-features=',
        '--name-IDs=',
        '--no-hinting',
        '--desubroutinize',
        '--recalc-bounds',
      ], { encoding: 'utf8' });
      if (result.status !== 0) {
        report.skipped = true;
        report.reason = (result.stderr || result.stdout || 'pyftsubset failed').trim().slice(0, 500);
        if (!existsSync(outputFile)) throw new Error(`Font subset failed and no existing subset is available: ${report.reason}`);
      }
    } finally {
      await rm(temporaryDirectory, { recursive: true, force: true });
    }
  }

  report.bytes = existsSync(outputFile) ? (await stat(outputFile)).size : 0;
  await writeFile(reportFile, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`UI font subset: ${(report.bytes / 1024).toFixed(1)} KiB for ${report.characterCount} characters${report.skipped ? ' (kept existing)' : ''}.`);
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
