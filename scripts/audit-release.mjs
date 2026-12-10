import { gzipSync } from 'node:zlib';
import { mkdir, readdir, readFile, stat, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const DIST = path.join(ROOT, 'dist');
const MAX_DIST_BYTES = 40 * 1024 * 1024;
const MAX_SCRIPT_STYLE_GZIP = 260 * 1024;
const MAX_SCRIPT_STYLE_RAW = 180 * 1024;
const BUILD_ABSOLUTE_MARKERS = [
  ROOT,
  ROOT.replaceAll('\\', '/'),
  '/home/zsl/',
  'C:\\\\',
  '\\\\Users\\\\',
];
const INTERNAL_MARKERS = [
  'sourceMappingURL=',
  'dist-debug',
  'debug.html',
  '/internal-preview/',
  'internal-preview',
  '__GSB_INTERNAL_DEBUG__',
  'debug-gateway.internal',
  '/api/internal/debug/',
  'webpack-internal://',
];

async function walk(directory) {
  const files = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const full = path.join(directory, entry.name);
    if (entry.isDirectory()) files.push(...await walk(full));
    else if (entry.isFile()) files.push(full);
  }
  return files;
}

function inlineDocumentParts(html) {
  const inlineScripts = [...html.matchAll(/<script\b(?![^>]*\bsrc=)[^>]*>([\s\S]*?)<\/script>/gi)].map((match) => match[1] ?? '');
  const inlineStyles = [...html.matchAll(/<style\b[^>]*>([\s\S]*?)<\/style>/gi)].map((match) => match[1] ?? '');
  return { inlineScripts, inlineStyles };
}

function markerHits(text, markers) {
  return markers.filter((marker) => marker && text.includes(marker));
}

async function main() {
  const files = await walk(DIST);
  const relative = files.map((file) => path.relative(DIST, file).replaceAll(path.sep, '/'));
  let totalBytes = 0;
  let rawScriptStyle = 0;
  let gzipScriptStyle = 0;
  const assets = [];
  const sourceMaps = [];
  const debugFiles = [];
  const leakHits = [];

  for (const file of files) {
    const info = await stat(file);
    totalBytes += info.size;
    const rel = path.relative(DIST, file).replaceAll(path.sep, '/');
    if (rel.endsWith('.map')) sourceMaps.push(rel);
    if (/(^|\/)(?:debug|dist-debug)(?:[./-]|$)/i.test(rel) || rel.endsWith('.d.ts')) debugFiles.push(rel);
    if (rel.endsWith('.js') || rel.endsWith('.css')) {
      rawScriptStyle += info.size;
      gzipScriptStyle += gzipSync(await readFile(file)).byteLength;
    }
    assets.push({ path: rel, bytes: info.size });
  }

  const indexPath = path.join(DIST, 'index.html');
  const html = await readFile(indexPath, 'utf8');
  const documentParts = inlineDocumentParts(html);
  const documentText = [html, ...documentParts.inlineScripts, ...documentParts.inlineStyles].join('\n');
  const absoluteHits = markerHits(documentText, BUILD_ABSOLUTE_MARKERS);
  const internalHits = markerHits(documentText, INTERNAL_MARKERS);
  if (absoluteHits.length) leakHits.push({ scope: 'document-inline', kind: 'absolute-path', markers: absoluteHits });
  if (internalHits.length) leakHits.push({ scope: 'document-inline', kind: 'internal-entry', markers: internalHits });

  for (const file of files) {
    const rel = path.relative(DIST, file).replaceAll(path.sep, '/');
    if (rel === 'index.html') continue;
    const info = await stat(file);
    const text = await readFile(file, 'utf8');
    const internalFileHits = markerHits(text, INTERNAL_MARKERS);
    if (internalFileHits.length) leakHits.push({ scope: rel, kind: 'internal-entry', markers: internalFileHits });
    const absoluteFileHits = markerHits(text, BUILD_ABSOLUTE_MARKERS);
    if (absoluteFileHits.length) leakHits.push({ scope: rel, kind: 'absolute-path', markers: absoluteFileHits });
  }

  const checks = {
    distExists: true,
    noSourceMaps: sourceMaps.length === 0,
    noDebugFiles: debugFiles.length === 0,
    noDocumentAbsolutePaths: absoluteHits.length === 0,
    noDocumentInternalEntries: internalHits.length === 0,
    noPublicInternalEntries: leakHits.length === 0,
    totalUnder40MiB: totalBytes <= MAX_DIST_BYTES,
    scriptStyleRawUnder180KiB: rawScriptStyle <= MAX_SCRIPT_STYLE_RAW,
    scriptStyleGzipUnder260KiB: gzipScriptStyle <= MAX_SCRIPT_STYLE_GZIP,
    noInlineScripts: documentParts.inlineScripts.length === 0,
    noInlineStyles: documentParts.inlineStyles.length === 0,
  };
  const passed = Object.values(checks).every(Boolean);
  const report = {
    generatedAt: new Date().toISOString(),
    passed,
    checks,
    totals: {
      files: files.length,
      totalBytes,
      totalMiB: Number((totalBytes / 1024 / 1024).toFixed(3)),
      scriptStyleRawBytes: rawScriptStyle,
      scriptStyleRawKiB: Number((rawScriptStyle / 1024).toFixed(2)),
      scriptStyleGzipBytes: gzipScriptStyle,
      scriptStyleGzipKiB: Number((gzipScriptStyle / 1024).toFixed(2)),
    },
    budgets: {
      maxDistBytes: MAX_DIST_BYTES,
      chosen: 'script+style raw <= 180 KiB; gzip <= 260 KiB',
      maxScriptStyleRawBytes: MAX_SCRIPT_STYLE_RAW,
      maxScriptStyleGzipBytes: MAX_SCRIPT_STYLE_GZIP,
    },
    sourceMaps,
    debugFiles,
    document: {
      inlineScriptBytes: documentParts.inlineScripts.reduce((sum, value) => sum + Buffer.byteLength(value), 0),
      inlineStyleBytes: documentParts.inlineStyles.reduce((sum, value) => sum + Buffer.byteLength(value), 0),
      absolutePathHits: absoluteHits,
      internalEntryHits: internalHits,
      cspPresent: /http-equiv="Content-Security-Policy"/i.test(html),
    },
    leakHits,
    assets,
  };

  await mkdir(path.join(ROOT, 'reports'), { recursive: true });
  await writeFile(path.join(ROOT, 'reports', 'release-audit.json'), `${JSON.stringify(report, null, 2)}\n`, 'utf8');
  const lines = [
    '# 公开发布范围审计',
    '',
    `结论：${passed ? '通过' : '未通过'}`,
    `- 产物总体积：${report.totals.totalMiB} MiB / 40 MiB`,
    `- 首屏 JS+CSS：${report.totals.scriptStyleRawKiB} KiB（gzip ${report.totals.scriptStyleGzipKiB} KiB）`,
    `- Source map 文件：${sourceMaps.length}`,
    `- 页面绝对构建路径命中：${absoluteHits.length}`,
    `- 页面内部预览入口命中：${internalHits.length}`,
    `- 公开文件中内部入口命中：${leakHits.length}`,
    `- 内联脚本 / 内联样式：${documentParts.inlineScripts.length} / ${documentParts.inlineStyles.length}`,
    '',
  ];
  await writeFile(path.join(ROOT, 'reports', 'release-audit.md'), `${lines.join('\n')}\n`, 'utf8');
  console.log(JSON.stringify(report.checks, null, 2));
  if (!passed) process.exitCode = 1;
}

main().catch((error) => {
  console.error(error instanceof Error ? error.stack ?? error.message : error);
  process.exitCode = 1;
});
