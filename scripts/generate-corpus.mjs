import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';
import { buildGlyphSvg } from './lib/dot-geometry.mjs';
import { FEATURE_SCENARIOS, ManuscriptBuilder, SEED, buildBatchDocument } from './lib/corpus-scenarios.mjs';
import { referenceSignature } from './lib/reference-resolve.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const IMPORT = path.join(ROOT, 'import');
const MANUSCRIPTS_DIR = path.join(IMPORT, 'manuscripts');
const GLYPH_DIR = path.join(IMPORT, 'glyphs');
const INTERNAL_DIR = path.join(IMPORT, 'internal');

function rmrf(target) {
  fs.rmSync(target, { recursive: true, force: true });
}

function writeJson(file, value) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, `${JSON.stringify(value, null, 2)}\n`, 'utf8');
}

function sha256Buffer(buffer) {
  return crypto.createHash('sha256').update(buffer).digest('hex');
}

function bandForBytes(bytes) {
  if (bytes <= 128 * 1024) return 'le128';
  if (bytes <= 512 * 1024) return '128-512';
  return 'over-512';
}

function main() {
  rmrf(MANUSCRIPTS_DIR);
  rmrf(GLYPH_DIR);
  rmrf(INTERNAL_DIR);
  fs.mkdirSync(MANUSCRIPTS_DIR, { recursive: true });
  fs.mkdirSync(GLYPH_DIR, { recursive: true });
  fs.mkdirSync(INTERNAL_DIR, { recursive: true });

  const documents = [];
  const glyphKeys = new Set();

  for (const scenario of FEATURE_SCENARIOS) {
    const builder = new ManuscriptBuilder(scenario.id, scenario.title, scenario.tags, SEED + scenario.id.length * 97 + scenario.id.charCodeAt(4) * 13);
    scenario.build(builder, builder.rng);
    const doc = builder.finish(scenario.targetKiB * 1024);
    documents.push({ doc, tags: scenario.tags, group: 'feature', targetBytes: scenario.targetKiB * 1024 });
    for (const key of builder.glyphKeys) glyphKeys.add(key);
  }

  const batchDocs = [];
  for (let index = 0; index < 100; index += 1) {
    const built = buildBatchDocument(index);
    batchDocs.push({ doc: built.doc, tags: built.tags, group: 'batch', targetBytes: built.targetBytes });
    for (const key of built.glyphKeys) glyphKeys.add(key);
  }
  documents.push(...batchDocs);

  const glyphEntries = [];
  for (const key of [...glyphKeys].sort()) {
    const [cellTypeText, maskText] = key.split(':');
    const cellType = Number(cellTypeText);
    const mask = Number(maskText);
    const dots = [];
    for (let dot = 1; dot <= cellType; dot += 1) if (mask & (1 << (dot - 1))) dots.push(dot);
    const glyphId = `g${cellType}-${mask}`;
    const svg = buildGlyphSvg(cellType, dots);
    const file = path.join(GLYPH_DIR, `${glyphId}.svg`);
    fs.writeFileSync(file, svg, 'utf8');
    const buffer = Buffer.from(svg, 'utf8');
    glyphEntries.push({
      id: glyphId,
      path: `glyphs/${glyphId}.svg`,
      cellType,
      mask,
      sha256: sha256Buffer(buffer),
      bytes: buffer.length,
    });
  }
  glyphEntries.sort((a, b) => (a.path < b.path ? -1 : 1));

  const manifestDocs = [];
  const oracleDocs = {};
  const manuscriptWhitelist = [];
  let totalBytes = 0;
  const batchTotalBytes = { value: 0 };

  for (const entry of documents) {
    const { doc, tags, group } = entry;
    const fileName = `${doc.docId}.json`;
    const file = path.join(MANUSCRIPTS_DIR, fileName);
    const serialized = `${JSON.stringify(doc, null, 2)}\n`;
    const buffer = Buffer.from(serialized, 'utf8');
    fs.writeFileSync(file, serialized, 'utf8');
    const bytes = buffer.length;
    totalBytes += bytes;
    if (group === 'batch') batchTotalBytes.value += bytes;
    const signature = referenceSignature(doc);
    oracleDocs[doc.docId] = signature;
    manifestDocs.push({
      docId: doc.docId,
      title: doc.title,
      file: `data/manuscripts/${fileName}`,
      bytes,
      band: bandForBytes(bytes),
      tags: [...new Set(tags)],
      batch: group === 'batch',
      group,
      units: doc.dotBlocks.length,
      declarations: doc.declarations.length,
      annotations: doc.annotations.length,
      gridRows: doc.grid.rows,
      gridCols: doc.grid.cols,
    });
    manuscriptWhitelist.push({
      docId: doc.docId,
      path: `data/manuscripts/${fileName}`,
      bytes,
      sha256: sha256Buffer(buffer),
    });
  }

  const batchDocIds = manifestDocs.filter((item) => item.batch).map((item) => item.docId);
  const manifest = {
    schema: 'gsb-braille-corpus-manifest/v1',
    seed: SEED,
    generatedBy: 'scripts/generate-corpus.mjs',
    count: manifestDocs.length,
    featureCount: manifestDocs.filter((item) => item.group === 'feature').length,
    batchCount: batchDocIds.length,
    batchTotalBytes: batchTotalBytes.value,
    totalBytes,
    defaultDocId: 'FEAT-SINGLE-01',
    batchDocIds,
    docs: manifestDocs,
  };
  writeJson(path.join(IMPORT, 'manifest.json'), manifest);
  writeJson(path.join(IMPORT, 'oracle.json'), {
    schema: 'gsb-braille-oracle/v1',
    seed: SEED,
    note: '由 scripts/lib/reference-resolve.mjs 独立参考实现固化，供 Vitest 与浏览器 E2E 逐项比对。',
    docs: oracleDocs,
  });

  const whitelist = {
    schema: 'gsb-public-whitelist/v1',
    issuedBy: '排版组·印前发布清单',
    bootstrapPaths: ['data/resource-whitelist.json', 'data/manifest.json', 'favicon.svg'],
    exactPaths: ['data/resource-whitelist.json', 'data/manifest.json', 'favicon.svg'],
    prefixes: ['glyphs/', 'data/manuscripts/'],
    glyphs: glyphEntries,
    manuscripts: manuscriptWhitelist,
  };
  writeJson(path.join(IMPORT, 'resource-whitelist.json'), whitelist);

  writeJson(path.join(INTERNAL_DIR, 'debug-mapping.json'), {
    kind: 'typeset-internal-debug-mapping',
    classification: 'internal-only',
    warning: '排版组内部调试映射，严禁进入对外公开目录或被公开路径访问。',
    entryName: 'braille-debug-mapping',
    sourcePath: 'src/internal/debug/debug-mapping.ts',
    mappings: [
      { unitId: 'U-DEBUG-0001', internalGridKey: 'dbg:r0:c0', debugColor: '#ff00ff', debugLayer: 'dot-debug' },
      { unitId: 'U-DEBUG-0002', internalGridKey: 'dbg:r0:c1', debugColor: '#00ffff', debugLayer: 'conflict-debug' },
    ],
    debugEndpoints: ['/internal/debug-mapping.json', '/debug/map'],
  });

  writeJson(path.join(INTERNAL_DIR, 'source-directory-index.json'), {
    kind: 'typeset-internal-source-index',
    classification: 'internal-only',
    warning: '源目录清单与内部入口名，仅供排版组内部使用，不得随公开产物发布。',
    entryNames: ['debug-entry', 'internal-review-console', 'braille-debug-mapping'],
    sourceRoot: 'src/internal',
    files: [
      'src/internal/debug/main.ts',
      'src/internal/debug/debug-mapping.ts',
      'src/internal/review/source-directory-index.ts',
      'scripts/internal/export-source-index.mjs',
    ],
    publicLeakPaths: ['/internal/source-directory-index.json', '/source-index.json', '/src/internal/debug/main.ts'],
  });

  writeJson(path.join(IMPORT, 'release-policy.json'), {
    schema: 'gsb-release-policy/v1',
    publicDir: 'dist',
    forbiddenPathPatterns: ['*.map', 'debug.html', '**/debug-mapping.json', '**/source-directory-index.json', '**/internal/**'],
    forbiddenTextSignatures: [
      'src/internal/',
      'debug-mapping',
      'source-directory-index',
      'debug-entry',
      'braille-debug-mapping',
      'uidfc5909d3',
      '/home/zsl/feedback',
      'codex-relay',
      'trace.jsonl',
      'B-run.cmd',
    ],
    bundleBudgetStrictBytes: 340 * 1024,
    bundleBudgetLooseBytes: 460 * 1024,
    batchDocCount: 100,
    batchTotalBytesLimit: 20 * 1024 * 1024,
    requireWhitelistGlyphRendered: true,
  });

  const bandCounts = manifestDocs.reduce((acc, item) => {
    acc[item.band] = (acc[item.band] ?? 0) + 1;
    return acc;
  }, {});
  const outOfRange = manifestDocs.filter((item) => item.bytes < 4096 || item.bytes > 512 * 1024);
  if (outOfRange.length > 0) {
    for (const item of outOfRange) {
      console.error(`corpus document out of 4KiB..512KiB range: ${item.docId} bytes=${item.bytes}`);
    }
    process.exit(1);
  }
  if (manifest.batchTotalBytes > 20 * 1024 * 1024) {
    console.error(`batch total ${manifest.batchTotalBytes} exceeds 20 MiB`);
    process.exit(1);
  }
  console.log(JSON.stringify({
    ok: true,
    documents: manifestDocs.length,
    features: manifest.featureCount,
    batch: manifest.batchCount,
    totalBytes,
    totalKiB: Math.round(totalBytes / 1024),
    batchTotalBytes: manifest.batchTotalBytes,
    batchMiB: (manifest.batchTotalBytes / 1024 / 1024).toFixed(2),
    glyphs: glyphEntries.length,
    bandCounts,
    minDocBytes: Math.min(...manifestDocs.map((item) => item.bytes)),
    maxDocBytes: Math.max(...manifestDocs.map((item) => item.bytes)),
  }, null, 2));
}

main();
