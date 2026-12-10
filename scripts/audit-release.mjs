#!/usr/bin/env node
// 发布范围核对：扫描真实 dist/，确保无 sourcemap、无内部调试映射/源目录索引、
// 产物脚本与样式中内部源路径/内部入口名零命中，并统计公开脚本+样式体积。
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const DIST = path.join(ROOT, 'dist');
const REPORTS = path.join(ROOT, 'reports');
fs.mkdirSync(REPORTS, { recursive: true });

const policy = JSON.parse(fs.readFileSync(path.join(ROOT, 'import', 'release-policy.json'), 'utf8'));
const TEXT_EXTENSIONS = new Set(['.html', '.js', '.mjs', '.css', '.json', '.svg', '.txt', '.map', '.webmanifest']);

function walk(dir, base = dir) {
  const output = [];
  if (!fs.existsSync(dir)) return output;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    const relative = path.relative(base, full).split(path.sep).join('/');
    if (entry.isDirectory()) output.push(...walk(full, base));
    else output.push({ full, relative });
  }
  return output;
}

function scanTree(rootDir) {
  const files = walk(rootDir);
  const findings = [];
  const signatureHits = [];
  const sourcemaps = [];
  const bundles = { js: [], css: [] };
  let totalBytes = 0;

  for (const file of files) {
    totalBytes += fs.statSync(file.full).size;
    const lower = file.relative.toLowerCase();
    if (lower.endsWith('.map')) sourcemaps.push(file.relative);
    if (/debug-mapping|source-directory-index/.test(lower) || lower.includes('internal/') || lower.startsWith('import/') || lower.startsWith('src/')) {
      findings.push({ type: 'forbidden-path', path: file.relative });
    }
    if (file.relative.startsWith('assets/') && file.relative.endsWith('.js')) {
      bundles.js.push({ path: file.relative, bytes: fs.statSync(file.full).size });
    }
    if (file.relative.startsWith('assets/') && file.relative.endsWith('.css')) {
      bundles.css.push({ path: file.relative, bytes: fs.statSync(file.full).size });
    }
    const ext = path.extname(file.relative).toLowerCase();
    if (TEXT_EXTENSIONS.has(ext) && !file.relative.endsWith('.map')) {
      const content = fs.readFileSync(file.full, 'utf8');
      for (const signature of policy.forbiddenTextSignatures) {
        let count = 0;
        let index = content.indexOf(signature);
        while (index !== -1) {
          count += 1;
          index = content.indexOf(signature, index + signature.length);
        }
        if (count > 0) signatureHits.push({ file: file.relative, signature, count });
      }
      if (/sourceMappingURL=/.test(content)) {
        signatureHits.push({ file: file.relative, signature: 'sourceMappingURL directive', count: (content.match(/sourceMappingURL=/g) ?? []).length });
      }
    }
  }
  return { files, findings, signatureHits, sourcemaps, bundles, totalBytes };
}

function runSelfTest() {
  const temp = fs.mkdtempSync(path.join(REPORTS, 'release-selftest-'));
  fs.mkdirSync(path.join(temp, 'internal', 'debug'), { recursive: true });
  fs.mkdirSync(path.join(temp, 'assets'), { recursive: true });
  fs.writeFileSync(path.join(temp, 'internal', 'debug', 'debug-mapping.json'), JSON.stringify({ entryName: 'debug-entry', sourcePath: 'src/internal/debug/debug-mapping.ts' }));
  fs.writeFileSync(path.join(temp, 'assets', 'app.js'), 'const leak = "src/internal/debug-entry uidfc5909d3";\n//# sourceMappingURL=app.js.map\n');
  fs.writeFileSync(path.join(temp, 'assets', 'app.js.map'), '{"version":3}');
  const result = scanTree(temp);
  fs.rmSync(temp, { recursive: true, force: true });
  const detectedPath = result.findings.some((item) => item.path.includes('debug-mapping'));
  const detectedSig = result.signatureHits.some((hit) => hit.signature === 'debug-entry');
  const detectedMap = result.sourcemaps.length === 1;
  const ok = detectedPath && detectedSig && detectedMap;
  console.log(JSON.stringify({ selfTest: true, ok, detectedPath, detectedSig, detectedMap, findings: result.findings.length, signatureHits: result.signatureHits.length, sourcemaps: result.sourcemaps.length }, null, 2));
  if (!ok) process.exit(1);
}

if (process.argv.includes('--self-test')) {
  runSelfTest();
  process.exit(0);
}

if (!fs.existsSync(DIST)) {
  console.error('dist/ 不存在，请先运行 npm run build');
  process.exit(1);
}

const scan = scanTree(DIST);
const bundleJsBytes = scan.bundles.js.reduce((sum, item) => sum + item.bytes, 0);
const bundleCssBytes = scan.bundles.css.reduce((sum, item) => sum + item.bytes, 0);
const bundleSumBytes = bundleJsBytes + bundleCssBytes;

const indexHtml = fs.readFileSync(path.join(DIST, 'index.html'), 'utf8');
const inlineScripts = (indexHtml.match(/<script\b[^>]*>([\s\S]*?)<\/script>/gi) ?? [])
  .map((tag) => ({ tag: tag.slice(0, 200), hasSrc: /\bsrc=/.test(tag), inlineBody: (tag.match(/<script\b[^>]*>([\s\S]*?)<\/script>/i)?.[1] ?? '').trim() }))
  .filter((item) => !item.hasSrc && item.inlineBody.length > 0);
const externalScripts = [...indexHtml.matchAll(/<script\b[^>]*\bsrc="([^"]+)"/gi)].map((match) => match[1]);
const stylesheetLinks = [...indexHtml.matchAll(/<link\b[^>]*rel="stylesheet"[^>]*href="([^"]+)"/gi)].map((match) => match[1]);

const whitelist = JSON.parse(fs.readFileSync(path.join(ROOT, 'import', 'resource-whitelist.json'), 'utf8'));
const missingGlyphs = whitelist.glyphs.filter((glyph) => !fs.existsSync(path.join(DIST, glyph.path))).map((glyph) => glyph.path);
const missingManuscripts = whitelist.manuscripts.filter((entry) => !fs.existsSync(path.join(DIST, entry.path))).map((entry) => entry.path);

const passed = scan.findings.length === 0
  && scan.signatureHits.length === 0
  && scan.sourcemaps.length === 0
  && inlineScripts.length === 0
  && missingGlyphs.length === 0
  && missingManuscripts.length === 0
  && externalScripts.length >= 1
  && stylesheetLinks.length >= 1;

const report = {
  generatedBy: 'scripts/audit-release.mjs',
  passed,
  publicDir: 'dist',
  fileCount: scan.files.length,
  totalBytes: scan.totalBytes,
  totalMiB: Number((scan.totalBytes / 1024 / 1024).toFixed(3)),
  bundles: {
    js: scan.bundles,
    css: scan.bundles.css,
    jsBytes: bundleJsBytes,
    cssBytes: bundleCssBytes,
    sumBytes: bundleSumBytes,
    sumKiB: Number((bundleSumBytes / 1024).toFixed(2)),
    strictLimitBytes: policy.bundleBudgetStrictBytes,
    looseLimitBytes: policy.bundleBudgetLooseBytes,
    withinStrict: bundleSumBytes <= policy.bundleBudgetStrictBytes,
    withinLoose: bundleSumBytes <= policy.bundleBudgetLooseBytes,
  },
  indexHtml: { externalScripts, stylesheetLinks, inlineScriptBlocks: inlineScripts },
  sourcemaps: scan.sourcemaps,
  forbiddenPathFindings: scan.findings,
  forbiddenSignatureHits: scan.signatureHits,
  missingWhitelistGlyphs: missingGlyphs,
  missingWhitelistManuscripts: missingManuscripts,
  publicPaths: scan.files.map((file) => file.relative).sort(),
};
fs.writeFileSync(path.join(REPORTS, 'release-scope-report.json'), `${JSON.stringify(report, null, 2)}\n`);

const markdown = [
  '# 公开产物发布范围核对',
  '',
  `- 结论：**${passed ? '通过 ✅' : '未通过 ❌'}**`,
  `- dist 文件数：${report.fileCount}，总体积 ${report.totalMiB} MiB`,
  `- 公开脚本+样式体积：${report.bundles.sumKiB} KiB（JS ${(bundleJsBytes / 1024).toFixed(1)} KiB + CSS ${(bundleCssBytes / 1024).toFixed(1)} KiB；严档 340 KiB / 松档 460 KiB）`,
  `- sourcemap 文件：${scan.sourcemaps.length}`,
  `- 禁用路径命中：${scan.findings.length}`,
  `- 内部源路径/入口名签名命中：${scan.signatureHits.length}`,
  `- index.html 内联手写脚本段：${inlineScripts.length}；外部脚本：${externalScripts.join(', ')}；样式：${stylesheetLinks.join(', ')}`,
  `- 白名单字形缺失：${missingGlyphs.length}；白名单稿件缺失：${missingManuscripts.length}`,
  '',
].join('\n');
fs.writeFileSync(path.join(REPORTS, 'release-scope-report.md'), `${markdown}\n`);
console.log(markdown);
if (!passed) {
  console.error(JSON.stringify({ findings: scan.findings, signatureHits: scan.signatureHits, sourcemaps: scan.sourcemaps, inlineScripts }, null, 2));
  process.exit(1);
}
