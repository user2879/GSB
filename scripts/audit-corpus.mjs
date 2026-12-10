#!/usr/bin/env node
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';
import { referenceSignature } from './lib/reference-resolve.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const IMPORT = path.join(ROOT, 'import');
const REPORTS = path.join(ROOT, 'reports');
fs.mkdirSync(REPORTS, { recursive: true });

const manifest = JSON.parse(fs.readFileSync(path.join(IMPORT, 'manifest.json'), 'utf8'));
const whitelist = JSON.parse(fs.readFileSync(path.join(IMPORT, 'resource-whitelist.json'), 'utf8'));
const policy = JSON.parse(fs.readFileSync(path.join(IMPORT, 'release-policy.json'), 'utf8'));

const checks = [];
const addCheck = (id, label, pass, detail) => checks.push({ id, label, pass: Boolean(pass), detail });

addCheck('doc-count', '语料文档总数为 122（22 特征 + 100 批次）', manifest.count === 122, `count=${manifest.count}`);
addCheck('batch-count', '连续预览批次恰好 100 份', manifest.batchCount === 100 && manifest.batchDocIds.length === 100, `batch=${manifest.batchCount}`);
addCheck('batch-size', '批次合计不超过 20 MiB', manifest.batchTotalBytes <= policy.batchTotalBytesLimit, `${(manifest.batchTotalBytes / 1048576).toFixed(2)} MiB`);

let rangeOk = true;
for (const doc of manifest.docs) {
  if (doc.bytes < 4096 || doc.bytes > 512 * 1024) rangeOk = false;
}
addCheck('size-range', '每份稿子在 4 KiB..512 KiB', rangeOk, `min=${Math.min(...manifest.docs.map((d) => d.bytes))} max=${Math.max(...manifest.docs.map((d) => d.bytes))}`);

const tagSet = new Set(manifest.docs.flatMap((doc) => doc.tags));
const requiredTags = ['single-cell', 'skew-rows', 'skew-cols', 'ratio-gt-100', 'empty-row', 'empty-col', 'merge', 'colspan', 'rowspan', 'conflict', 'duplicate', 'orphan-annotation', 'eight-dot', 'security-adversarial'];
const missingTags = requiredTags.filter((tag) => !tagSet.has(tag));
addCheck('shape-coverage', '任务书要求的全部形态标签均有语料', missingTags.length === 0, `missing=${missingTags.join(',') || 'none'}`);

const sha256 = (buffer) => crypto.createHash('sha256').update(buffer).digest('hex');
let glyphErrors = [];
for (const glyph of whitelist.glyphs) {
  const file = path.join(IMPORT, glyph.path);
  if (!fs.existsSync(file)) { glyphErrors.push(`missing ${glyph.path}`); continue; }
  const buffer = fs.readFileSync(file);
  if (buffer.length !== glyph.bytes) glyphErrors.push(`bytes mismatch ${glyph.path}`);
  if (sha256(buffer) !== glyph.sha256) glyphErrors.push(`sha mismatch ${glyph.path}`);
}
addCheck('whitelist-glyph-files', '白名单字形文件存在且哈希一致', glyphErrors.length === 0, `glyphs=${whitelist.glyphs.length} errors=${glyphErrors.length}`);

let manuscriptErrors = [];
for (const entry of whitelist.manuscripts) {
  const file = path.join(IMPORT, entry.path.replace(/^data\//, ''));
  if (!fs.existsSync(file)) { manuscriptErrors.push(`missing ${entry.path}`); continue; }
  const buffer = fs.readFileSync(file);
  if (buffer.length !== entry.bytes || sha256(buffer) !== entry.sha256) manuscriptErrors.push(`hash mismatch ${entry.docId}`);
}
addCheck('whitelist-manuscripts', '白名单稿件条目与文件字节/哈希一致', manuscriptErrors.length === 0, `docs=${whitelist.manuscripts.length} errors=${manuscriptErrors.length}`);

let referencedGlyphs = new Set();
let referenceStats = { conflictCells: 0, conflictDecls: 0, orphanAnnotations: 0, mergedCells: 0, units: 0, annotations: 0, unbound: 0 };
for (const docMeta of manifest.docs) {
  const doc = JSON.parse(fs.readFileSync(path.join(IMPORT, 'manuscripts', `${docMeta.docId}.json`), 'utf8'));
  for (const block of doc.dotBlocks) referencedGlyphs.add(block.glyphPath);
  const sig = referenceSignature(doc);
  referenceStats.units += doc.dotBlocks.length;
  referenceStats.annotations += doc.annotations.length;
  for (const cell of sig.cells) {
    if (cell.conflictDeclIds.length > 0) { referenceStats.conflictCells += 1; referenceStats.conflictDecls += cell.conflictDeclIds.length; }
    if (cell.rowSpan > 1 || cell.colSpan > 1) referenceStats.mergedCells += 1;
    if (cell.annotationIds.length > 0 && cell.unitId === null) referenceStats.orphanAnnotations += 1;
  }
  for (const annotation of doc.annotations) {
    if (!sig.annotationCell[annotation.annotationId]) referenceStats.unbound += 1;
  }
}
const unlistedGlyphs = [...referencedGlyphs].filter((g) => !whitelist.glyphs.some((entry) => entry.path === g));
addCheck('referenced-glyphs-whitelisted', '稿件引用的每个字形都在白名单中', unlistedGlyphs.length === 0, `referenced=${referencedGlyphs.size} unlisted=${unlistedGlyphs.length}`);
addCheck('reference-binding-zero', '参考解析器对全部语料无未挂接批注', referenceStats.unbound === 0, `unbound=${referenceStats.unbound}`);

const passed = checks.every((check) => check.pass);
const report = {
  generatedBy: 'scripts/audit-corpus.mjs',
  passed,
  corpus: {
    count: manifest.count,
    featureCount: manifest.featureCount,
    batchCount: manifest.batchCount,
    totalBytes: manifest.totalBytes,
    batchTotalBytes: manifest.batchTotalBytes,
    bandCounts: manifest.docs.reduce((acc, doc) => { acc[doc.band] = (acc[doc.band] ?? 0) + 1; return acc; }, {}),
    minBytes: Math.min(...manifest.docs.map((d) => d.bytes)),
    maxBytes: Math.max(...manifest.docs.map((d) => d.bytes)),
    tagCoverage: [...tagSet].sort(),
  },
  whitelist: { glyphCount: whitelist.glyphs.length, manuscriptCount: whitelist.manuscripts.length },
  referenceStats,
  checks,
};
fs.writeFileSync(path.join(REPORTS, 'corpus-metrics.json'), `${JSON.stringify(report, null, 2)}\n`);
console.log(JSON.stringify({ passed, checks: checks.map((c) => ({ id: c.id, pass: c.pass, detail: c.detail })), referenceStats }, null, 2));
if (!passed) process.exit(1);
