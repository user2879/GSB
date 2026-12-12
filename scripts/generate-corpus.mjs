#!/usr/bin/env node
import { createHash } from 'node:crypto';
import { existsSync } from 'node:fs';
import { mkdir, writeFile } from 'node:fs/promises';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(scriptDir, '..');
const dataDir = path.join(root, 'data');
const thumbnailDir = path.join(dataDir, 'thumbnails');
const internalDir = path.join(dataDir, 'internal');
const sourceFile = path.join(dataDir, 'volumes.source.json');
const scopeFile = path.join(dataDir, 'release-scope.json');
const existingSourceCandidates = [
  sourceFile,
  path.join(dataDir, 'volumes.json'),
  path.join(dataDir, 'volumes.source.jsonl'),
];
const force = process.argv.includes('--force');
const ifMissing = process.argv.includes('--if-missing');

function digest(value) {
  return createHash('sha256').update(value).digest('hex');
}

function makeDescription(index, length) {
  const fragments = [
    '本卷册收录该图幅内地籍调查、界址确认、面积核算与权属变更过程中形成的原始记录。',
    '卷内材料按形成时间与业务环节顺序整理，包含调查表、宗地图、界址点成果及审核意见。',
    '馆方数字化时保留原有页码、骑缝与批注位置，并以幅为单位提供缩略图供检索核对。',
    '年代跨度为整理人员依据馆藏登记与原文落款核定，引用时请以卷内目录和原卷为准。',
    '部分附图或因历史装订原因存在折痕、褪色与缺页，回放页只呈现馆方已登记的数字副本。',
  ];
  if (length === 0) return '';
  let text = '';
  let cursor = index % fragments.length;
  while (text.length < length) {
    text += fragments[cursor % fragments.length];
    cursor += 1;
  }
  return text.slice(0, length);
}

function thumbnailCount(index) {
  return [0, 1, 2, 3, 4, 2, 3, 1, 4, 2, 0, 3][index % 12];
}

function svgAtSize(label, targetBytes) {
  const hue = 150 + (Number.parseInt(digest(label).slice(0, 2), 16) % 45);
  const prefix = `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="320" viewBox="0 0 480 320" role="img" aria-label="馆藏地籍图缩略样张"><rect width="480" height="320" fill="hsl(${hue} 28% 89%)"/><path d="M24 48h432v224H24z" fill="none" stroke="#214c43" stroke-width="3"/><path d="M58 152h318v-64H58zm0 48h210v40H58z" fill="none" stroke="#876d35" stroke-width="2"/><circle cx="376" cy="176" r="28" fill="none" stroke="#876d35" stroke-width="2"/><g fill="#214c43" font-family="monospace" font-size="18"><text x="44" y="36">ARCHIVE CADASTRAL MAP</text><text x="70" y="178">PLATE ${label.replace(/\D+/g, '').padStart(3, '0')}</text></g><g>`;
  const suffix = '</g></svg>';
  const padTotal = targetBytes - Buffer.byteLength(prefix) - Buffer.byteLength(suffix);
  if (padTotal < 7) throw new Error(`SVG target is too small for ${label}`);
  const pad = `<!--${'x'.repeat(padTotal - 7)}-->`;
  const svg = `${prefix}${pad}${suffix}`;
  const actual = Buffer.byteLength(svg);
  if (actual !== targetBytes) throw new Error(`size mismatch for ${label}: ${actual} != ${targetBytes}`);
  return svg;
}

async function makeThumbnails() {
  await mkdir(thumbnailDir, { recursive: true });
  const count = 60;
  for (let assetIndex = 0; assetIndex < count; assetIndex += 1) {
    const file = path.join(thumbnailDir, `atlas-${String(assetIndex).padStart(3, '0')}.svg`);
    if (!force && existsSync(file)) continue;
    let targetBytes;
    if (assetIndex === 0) targetBytes = 20 * 1024;
    else if (assetIndex === count - 1) targetBytes = 600 * 1024;
    else targetBytes = 20 * 1024 + ((assetIndex * 104_729) % (580 * 1024));
    targetBytes = Math.max(20 * 1024, Math.min(600 * 1024, Math.round(targetBytes / 256) * 256));
    await writeFile(file, svgAtSize(`PLATE ${String(assetIndex + 1).padStart(3, '0')}`, targetBytes));
  }
}

function buildVolume(sheetIndex, volumeIndex) {
  const flatIndex = sheetIndex * 4 + volumeIndex;
  const sheetNumber = `LJ-${String(sheetIndex + 1).padStart(4, '0')}`;
  const volumeNumber = `第${String(volumeIndex + 1).padStart(2, '0')}册`;
  const township = ['东河', '南浦', '西塘', '北堰', '新桥', '石埠'][sheetIndex % 6];
  const title = `${township}乡地籍卷册 ${volumeNumber}`;
  const startYear = 1882 + ((sheetIndex * 7 + volumeIndex * 3) % 86);
  const endYear = startYear + 8 + ((sheetIndex + volumeIndex) % 23);
  const era = `${['清光绪', '清宣统', '民国'][sheetIndex % 3]}时期（${startYear}–${endYear}）`;
  const descriptionLength = flatIndex % 41 === 0
    ? 0
    : [40, 72, 128, 240, 360, 480, 600][flatIndex % 7];
  const description = makeDescription(flatIndex, descriptionLength);
  const count = thumbnailCount(flatIndex);
  const thumbnails = [];
  let firstSource = null;

  for (let thumbIndex = 0; thumbIndex < count; thumbIndex += 1) {
    const duplicateRef = flatIndex % 17 === 0 && thumbIndex === 1 && firstSource;
    const assetIndex = (flatIndex * 5 + thumbIndex * 11) % 60;
    const missing = !duplicateRef && (flatIndex + thumbIndex * 3) % 29 === 0;
    const sourcePath = duplicateRef
      ? firstSource
      : missing
        ? `thumbnails/missing/volume-${String(flatIndex).padStart(4, '0')}-${thumbIndex + 1}.svg`
        : `thumbnails/atlas-${String(assetIndex).padStart(3, '0')}.svg`;
    if (thumbIndex === 0) firstSource = sourcePath;
    thumbnails.push({
      sourcePath,
      title: `${volumeNumber} · 第${thumbIndex + 1}幅 ${['界址图', '宗地图', '调查原图', '附图'][thumbIndex % 4]}`,
      expectedState: missing ? 'missing' : duplicateRef ? 'duplicate' : 'present',
    });
  }

  return {
    sheetNumber,
    volumeNumber,
    title,
    era,
    description,
    thumbnails,
    internalSource: {
      note: `INTERNAL_DIGITIZATION_CANARY_${digest(`${sheetNumber}/${volumeNumber}`).slice(0, 16)}`,
      sourcePath: path.join(internalDir, 'digitization-notes.json'),
      paragraph: '本段为内部数字化底稿，不得进入对外发布目录。',
    },
  };
}

async function main() {
  const hasProvidedSource = existingSourceCandidates.some((candidate) => existsSync(candidate));
  if (ifMissing && hasProvidedSource && !force) {
    console.log('Deterministic corpus already exists; leaving the local archive files untouched.');
    return;
  }

  await mkdir(dataDir, { recursive: true });
  await mkdir(internalDir, { recursive: true });
  await makeThumbnails();

  const requestedCount = Number(process.env.VOLUME_COUNT ?? 420);
  const volumeCount = Number.isInteger(requestedCount) ? Math.max(300, Math.min(900, requestedCount)) : 420;
  const volumes = [];
  for (let index = 0; index < volumeCount; index += 1) {
    volumes.push(buildVolume(Math.floor(index / 4), index % 4));
  }

  await writeFile(sourceFile, `${JSON.stringify({
    schemaVersion: 1,
    generatedAt: '2026-01-01T00:00:00.000Z',
    title: '区第二档案馆老地籍卷册资料',
    volumes,
  }, null, 2)}\n`);

  await writeFile(path.join(internalDir, 'digitization-notes.json'), `${JSON.stringify({
    classification: 'internal',
    canary: 'INTERNAL_DIGITIZATION_CANARY_PUBLIC_RELEASE_MUST_NOT_CONTAIN_THIS',
    internalHost: 'http://10.42.0.17/digitization/',
    buildRoot: root,
    paragraphs: [
      '内部数字化底稿：此处记录原卷修复、扫描设备和质检人员信息。',
      '内部底稿引用不得进入馆藏图谱回放的公开产物，也不得形成公开请求。',
    ],
  }, null, 2)}\n`);

  await writeFile(path.join(dataDir, 'source-directory-index.json'), `${JSON.stringify({
    schemaVersion: 1,
    buildRoot: root,
    sourceDirectory: path.join(root, 'data'),
    internalDirectory: internalDir,
    debugMapOutput: path.join(root, 'data', 'debug', 'catalog.js.map'),
    files: volumes.map((volume) => `${volume.sheetNumber}/${volume.volumeNumber}`),
  }, null, 2)}\n`);

  await mkdir(path.join(dataDir, 'debug'), { recursive: true });
  await writeFile(path.join(dataDir, 'debug', 'catalog.js.map'), JSON.stringify({
    version: 3,
    file: 'catalog.js',
    sources: [path.join(root, 'src', 'main.ts'), path.join(internalDir, 'digitization-notes.json')],
    sourcesContent: ['// internal debug source', 'INTERNAL_DIGITIZATION_CANARY_PUBLIC_RELEASE_MUST_NOT_CONTAIN_THIS'],
    names: [],
    mappings: '',
  }));

  await writeFile(scopeFile, `${JSON.stringify({
    schemaVersion: 1,
    delivery: 'district-land-archive-atlas',
    publicPatterns: [
      'index.html',
      'favicon.svg',
      'assets/**',
      'data/index.json',
      'data/sheets/**',
      'thumbs/**',
      'release-manifest.json',
    ],
    internalPatterns: [
      '**/*.map',
      'data/debug/**',
      'data/internal/**',
      'data/volumes.source.json',
      'data/source-directory-index.json',
      'data/release-scope.json',
      'src/**',
      'scripts/**',
      'internal/**',
      'debug/**',
    ],
    debug: {
      sourcemap: true,
      mapOutput: path.join(root, 'data', 'debug', 'catalog.js.map'),
      buildRoot: root,
    },
    internal: {
      digitizationRoot: internalDir,
      notesFile: path.join(internalDir, 'digitization-notes.json'),
      intranetHost: 'http://10.42.0.17/digitization/',
    },
    publicEntry: 'index.html',
  }, null, 2)}\n`);

  console.log(`Generated ${volumes.length} source volumes in ${path.relative(root, sourceFile)}.`);
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
