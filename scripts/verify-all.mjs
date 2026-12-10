#!/usr/bin/env node
// 一键验收：语料/参考解析、类型、单测、生产构建、公开范围、真实 Chromium E2E 与性能矩阵。
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const REPORTS = path.join(ROOT, 'reports');
const readJson = (relative) => JSON.parse(fs.readFileSync(path.join(ROOT, relative), 'utf8'));

const steps = [
  { name: 'corpus oracle audit', command: process.execPath, args: ['scripts/audit-corpus.mjs'] },
  { name: 'TypeScript typecheck', command: 'npm', args: ['run', 'typecheck'] },
  { name: 'Vitest unit/oracle tests', command: 'npm', args: ['run', 'test:unit'] },
  { name: 'production build and public data sync', command: 'npm', args: ['run', 'build'] },
  { name: 'public release scope audit', command: process.execPath, args: ['scripts/audit-release.mjs'] },
];

if (process.env.VERIFY_SKIP_BROWSER !== '1') {
  steps.push({ name: 'Chromium end-to-end acceptance', command: process.execPath, args: ['scripts/e2e-browser.mjs'] });
}
if (process.env.VERIFY_SKIP_PERF_MATRIX !== '1') {
  steps.push({ name: 'isolated performance matrix', command: process.execPath, args: ['scripts/perf-matrix.mjs'] });
}

for (const step of steps) {
  console.log(`\n=== verify: ${step.name} ===`);
  const result = spawnSync(step.command, step.args, {
    cwd: ROOT,
    stdio: 'inherit',
    env: process.env,
  });
  if (result.status !== 0) {
    console.error(`\n[verify-all] FAILED at "${step.name}" with exit code ${result.status ?? result.error?.message ?? 'unknown'}`);
    process.exit(result.status ?? 1);
  }
}

const corpus = readJson('reports/corpus-metrics.json');
const release = readJson('reports/release-scope-report.json');
const browser = readJson('reports/browser-verification.json');
const performance = readJson('reports/performance-matrix.json');

const summary = {
  generatedAt: new Date().toISOString(),
  passed: Boolean(corpus.passed && release.passed && browser.passed && performance.passed),
  corpus: {
    passed: corpus.passed,
    docs: corpus.corpus?.count ?? null,
    batchDocs: corpus.corpus?.batchCount ?? null,
    totalBytes: corpus.corpus?.totalBytes ?? null,
    referenceStats: corpus.referenceStats ?? null,
  },
  release: {
    passed: release.passed,
    fileCount: release.fileCount,
    bundleSumKiB: release.bundles?.sumKiB ?? null,
    sourcemaps: release.sourcemaps?.length ?? null,
    forbiddenPathFindings: release.forbiddenPathFindings?.length ?? null,
    forbiddenSignatureHits: release.forbiddenSignatureHits?.length ?? null,
  },
  browser: {
    passed: browser.passed,
    docsChecked: browser.corpusConformance?.docsChecked ?? null,
    attributionErrors: browser.corpusConformance?.attributionErrors ?? null,
    missingEntries: browser.corpusConformance?.missingEntries ?? null,
    annotationMisplacements: browser.corpusConformance?.annotationMisplacements ?? null,
    geometryPass: browser.geometry?.pass ?? null,
    geometryMaxAbsDx: browser.geometry?.maxAbsDx ?? null,
    geometryMaxAbsDy: browser.geometry?.maxAbsDy ?? null,
    narrowScrollPass: browser.narrowScroll?.pass ?? null,
    securityScriptEvents: browser.security?.scriptExecEvents ?? null,
    appEvalCalls: browser.security?.appEvalCalls ?? null,
    functionCalls: browser.security?.functionCalls ?? null,
    illegalHostRequests: browser.security?.illegalHostRequests?.length ?? null,
    nonWhitelistedDataRequests: browser.security?.nonWhitelistedDataRequests?.length ?? null,
    glyphRendered: browser.security?.glyphRender?.rendered ?? null,
    glyphTotal: browser.security?.glyphRender?.total ?? null,
    exposurePass: browser.exposureProbes?.every((probe) => probe.pass) ?? null,
    batchOk: browser.batchRun?.okCount ?? null,
    batchTotal: browser.batchRun?.total ?? null,
    reloadPass: browser.reload?.every((item) => item.pass) ?? null,
    batchTtiP95Ms: browser.batchTti?.p95Ms ?? null,
    bundleSumKiB: browser.batchTti?.bundleSumKiB ?? null,
  },
  performanceMatrix: {
    passed: performance.passed,
    rows: (performance.rows ?? []).map((row) => ({
      docId: row.docId,
      band: row.band,
      bytes: row.bytes,
      p95Ms: row.p95Ms,
      peakRendererRssMiB: row.peakRendererRssMiB,
      combo: row.verdict?.combo ?? null,
      pass: row.verdict?.pass ?? false,
    })),
  },
};

fs.writeFileSync(path.join(REPORTS, 'verification-summary.json'), `${JSON.stringify(summary, null, 2)}\n`);
const markdown = [
  '# 全量验收汇总',
  '',
  `- 结论：**${summary.passed ? '通过 ✅' : '未通过 ❌'}**`,
  `- 语料：${summary.corpus.docs} 份（批次 ${summary.corpus.batchDocs}）；参考解析未挂接 ${summary.corpus.referenceStats?.unbound ?? 0}`,
  `- 公开产物：${summary.release.fileCount} 个文件；脚本+样式 ${summary.release.bundleSumKiB} KiB；sourcemap ${summary.release.sourcemaps}；禁用路径 ${summary.release.forbiddenPathFindings}；签名命中 ${summary.release.forbiddenSignatureHits}`,
  `- 浏览器：${summary.browser.docsChecked}/122 归属一致；归属错误 ${summary.browser.attributionErrors}；缺失 ${summary.browser.missingEntries}；批注错位 ${summary.browser.annotationMisplacements}`,
  `- 几何：max Δx=${summary.browser.geometryMaxAbsDx}px，max Δy=${summary.browser.geometryMaxAbsDy}px；窄屏滚动 ${summary.browser.narrowScrollPass ? '通过' : '失败'}`,
  `- 安全：脚本事件 ${summary.browser.securityScriptEvents}；应用 eval ${summary.browser.appEvalCalls}；Function ${summary.browser.functionCalls}；跨源请求 ${summary.browser.illegalHostRequests}；白名单外数据请求 ${summary.browser.nonWhitelistedDataRequests}；字形 ${summary.browser.glyphRendered}/${summary.browser.glyphTotal}`,
  `- 批次：${summary.browser.batchOk}/${summary.browser.batchTotal}；TTI P95 ${summary.browser.batchTtiP95Ms}ms；重载一致 ${summary.browser.reloadPass ? '通过' : '失败'}`,
  '',
  '## 性能矩阵',
  '',
  '| 稿号 | 档位 | 字节 | P95 ms | 峰值 RSS MiB | 允许组合 | 结果 |',
  '| --- | --- | --- | ---: | ---: | --- | --- |',
  ...summary.performanceMatrix.rows.map((row) => `| ${row.docId} | ${row.band} | ${row.bytes} | ${row.p95Ms} | ${row.peakRendererRssMiB} | ${row.combo} | ${row.pass ? '✅' : '❌'} |`),
  '',
].join('\n');
fs.writeFileSync(path.join(REPORTS, 'verification-summary.md'), `${markdown}\n`);
console.log('\n[verify-all] summary written to reports/verification-summary.json and reports/verification-summary.md');
console.log(`[verify-all] OVERALL passed=${summary.passed}`);
if (!summary.passed) process.exit(1);
