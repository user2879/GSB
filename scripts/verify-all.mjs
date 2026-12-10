// 一键总验收编排：语料生成/同步 → 类型 → 单测 → 语料指标审计 → 公开构建
// → 发布核对器自检 → 发布范围核对 → 真实 Chromium E2E → 汇总 reports/verification-report.json。
// 任一阶段失败即终止并以非零码退出；最后的闸门汇总再独立核对所有报告的验收阈值。
// 用法：node scripts/verify-all.mjs
import { spawnSync } from 'node:child_process';
import { existsSync, readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const reportsDir = join(root, 'reports');
mkdirSync(reportsDir, { recursive: true });

const npmCmd = process.platform === 'win32' ? 'npm.cmd' : 'npm';
const stages = [
  { id: 'gen-corpus', label: '生成确定性语料（≥400 条）', script: 'gen:corpus' },
  { id: 'sync-data', label: '同步公开数据副本到 public/data', script: 'sync:data' },
  { id: 'typecheck', label: 'TypeScript 类型检查', script: 'typecheck' },
  { id: 'unit-test', label: 'Vitest 单元测试', script: 'test:unit' },
  { id: 'audit-corpus', label: '语料安全/保真/图标指标审计', script: 'audit:corpus' },
  { id: 'build-public', label: '构建公开产物 dist（Vite，无 sourcemap）', script: 'build' },
  { id: 'audit-release-selftest', label: '发布核对器泄漏夹具自检', script: 'audit:self-test' },
  { id: 'audit-release', label: '公开产物发布范围核对', script: 'audit:release' },
  { id: 'e2e-browser', label: '真实 Chromium 端到端验收（5 个规格）', script: 'e2e' },
];

const stageResults = [];
const startedAt = new Date();

function banner(message) {
  const line = '='.repeat(72);
  process.stdout.write(`\n${line}\n▶ ${message}\n${line}\n`);
}

function readJson(name) {
  const path = join(reportsDir, name);
  if (!existsSync(path)) return null;
  return JSON.parse(readFileSync(path, 'utf8'));
}

for (const stage of stages) {
  banner(`${stage.id} — ${stage.label}`);
  const t0 = Date.now();
  const result = spawnSync(npmCmd, ['run', stage.script], {
    cwd: root,
    stdio: 'inherit',
    env: process.env,
  });
  const durationMs = Date.now() - t0;
  const ok = result.status === 0;
  stageResults.push({
    id: stage.id,
    label: stage.label,
    script: stage.script,
    ok,
    exitCode: result.status ?? -1,
    signal: result.signal ?? null,
    durationMs,
  });
  if (!ok) {
    const failedReport = {
      generatedAt: new Date().toISOString(),
      startedAt: startedAt.toISOString(),
      finishedAt: new Date().toISOString(),
      node: process.version,
      platform: process.platform,
      overallPassed: false,
      failedStage: stage.id,
      stages: stageResults,
      checks: [],
    };
    writeFileSync(join(reportsDir, 'verification-report.json'), JSON.stringify(failedReport, null, 2) + '\n');
    process.stderr.write(`\n✖ 阶段 ${stage.id} 失败（exit=${result.status}），总验收中止。\n`);
    process.exit(1);
  }
  process.stdout.write(`✔ 阶段 ${stage.id} 完成（${(durationMs / 1000).toFixed(1)}s）\n`);
}

// ---- 汇总与独立闸门核对 -------------------------------------------------
const corpus = readJson('corpus-metrics.json');
const release = readJson('release-scope-report.json');
const browserSecurity = readJson('browser-security-metrics.json');
const browserPerformance = readJson('browser-performance.json');
const browserRelease = readJson('browser-release-check.json');
const playwright = readJson('playwright-results.json');

const checks = [];
const addCheck = (id, label, pass, detail) => checks.push({ id, label, pass: Boolean(pass), detail });

// 需求 1/2/3：Node 同核审计 + 真实浏览器全量签名。
addCheck(
  'corpus-size',
  '语料不少于 400 条',
  (corpus?.corpus?.commentCount ?? 0) >= 400,
  `commentCount=${corpus?.corpus?.commentCount ?? 'missing'}`,
);
addCheck(
  'corpus-audit-passed',
  '语料审计脚本结论 passed=true',
  corpus?.passed === true,
  `passed=${corpus?.passed ?? 'missing'}`,
);
const retentionRate = browserSecurity?.metrics?.retentionRate ?? corpus?.retention?.rate ?? 0;
const charAccuracy = browserSecurity?.metrics?.textCharAccuracy ?? corpus?.textFidelity?.charAccuracy ?? 0;
addCheck('retention-95', '合法结构保留率 ≥ 95%', retentionRate >= 0.95, `retention=${(retentionRate * 100).toFixed(2)}%`);
addCheck('text-fidelity-99', '可见文字字面一致率 ≥ 99%', charAccuracy >= 0.99, `charAccuracy=${(charAccuracy * 100).toFixed(3)}%`);
addCheck(
  'browser-script-exec-zero',
  '真实浏览器中批注触发脚本执行事件总数为 0',
  browserSecurity?.scriptExecution?.totalEvents === 0,
  `totalEvents=${browserSecurity?.scriptExecution?.totalEvents ?? 'missing'}`,
);
addCheck(
  'browser-illegal-host-zero',
  '真实浏览器中向非白名单主机请求数为 0',
  Array.isArray(browserSecurity?.network?.illegalHosts) && browserSecurity.network.illegalHosts.length === 0 &&
    Array.isArray(browserSecurity?.network?.blockedByRoute) && browserSecurity.network.blockedByRoute.length === 0,
  `illegalHosts=${JSON.stringify(browserSecurity?.network?.illegalHosts ?? 'missing')}`,
);
addCheck(
  'browser-icon-decision-match',
  '全部图标条目落在显示/占位且与白名单决策一致',
  (browserSecurity?.metrics?.iconMismatches?.length ?? 1) === 0 &&
    (browserSecurity?.metrics?.iconTotal ?? 0) === 390,
  `iconTotal=${browserSecurity?.metrics?.iconTotal ?? 'missing'} mismatches=${browserSecurity?.metrics?.iconMismatches?.length ?? 'missing'}`,
);

// 需求 4：按保留率分档的 P95（本语料保留率 100% ≥ 97%，适用 ≤50ms 严档）。
const latencyLimitMs = retentionRate >= 0.97 ? 50 : retentionRate >= 0.95 ? 60 : null;
const p95Detached = browserPerformance?.detachedBatch?.p95;
const p95Ui = browserPerformance?.uiMetricP95Ms;
const p95Live = browserPerformance?.livePopupOpen?.p95;
addCheck(
  'latency-tier',
  '保留率分档确定（≥97%→50ms；95–96%→60ms）',
  latencyLimitMs !== null,
  `retention=${(retentionRate * 100).toFixed(2)}% -> limit=${latencyLimitMs}ms`,
);
addCheck(
  'latency-p95-batch',
  '200 条窗口内核批量 P95 达标',
  latencyLimitMs !== null && typeof p95Detached === 'number' && p95Detached <= latencyLimitMs,
  `detachedBatchP95=${p95Detached ?? 'missing'}ms`,
);
addCheck(
  'latency-p95-ui',
  '页面批量指标 UI 的 P95 达标',
  latencyLimitMs !== null && typeof p95Ui === 'number' && p95Ui <= latencyLimitMs,
  `uiP95=${p95Ui ?? 'missing'}ms`,
);
addCheck(
  'latency-p95-live-popup',
  '200 条逐条提交到弹窗可读的实测 P95 达标',
  latencyLimitMs !== null && typeof p95Live === 'number' && p95Live <= latencyLimitMs,
  `livePopupP95=${p95Live ?? 'missing'}ms`,
);
addCheck(
  'perf-security-events-zero',
  '性能窗口内脚本/弹窗/错误事件为 0',
  browserPerformance?.securityEvents === 0,
  `securityEvents=${browserPerformance?.securityEvents ?? 'missing'}`,
);

// 需求 5/6/8：公开产物范围核对与浏览器侧资源/图标核验。
addCheck(
  'release-passed',
  '发布范围核对器对真实 dist 结论 passed=true',
  release?.passed === true,
  `passed=${release?.passed ?? 'missing'} exposedCount=${release?.exposedCount ?? 'missing'}`,
);
addCheck(
  'release-exposed-zero',
  '公开产物内部调试路径/内部主机/联调接口暴露计数为 0',
  release?.exposedCount === 0 && Array.isArray(release?.exposures) && release.exposures.length === 0,
  `exposedCount=${release?.exposedCount ?? 'missing'}`,
);
const distBytes = release?.resourceScope?.totalBytes ?? 0;
addCheck(
  'release-size-limit',
  '公开产物规模 ≤ 40 MiB',
  distBytes > 0 && distBytes <= 40 * 1024 * 1024,
  `${(distBytes / 1024 / 1024).toFixed(2)} MiB`,
);
const entryRefs = release?.resourceScope?.entryReferences ?? [];
addCheck(
  'release-entry-resources',
  '公开产物入口脚本/样式/图标资源完整可用',
  entryRefs.length > 0 && entryRefs.every((ref) => ref.ok),
  entryRefs.map((ref) => `${ref.ref ?? ref.rel ?? ref.path ?? ref.url}:${ref.ok ? 'ok' : 'missing'}`).join(', ') || 'missing',
);
addCheck(
  'browser-release-leaks-zero',
  '浏览器侧对 dist 文本的内部签名扫描为 0 命中',
  Array.isArray(browserRelease?.distInternalLeaks) && browserRelease.distInternalLeaks.length === 0,
  `leaks=${browserRelease?.distInternalLeaks?.length ?? 'missing'}`,
);
addCheck(
  'browser-origin-responses-ok',
  '公开站点自身资源响应无 4xx/5xx',
  Array.isArray(browserRelease?.originResponseFailures) && browserRelease.originResponseFailures.length === 0,
  `failures=${JSON.stringify(browserRelease?.originResponseFailures ?? 'missing')}`,
);
addCheck(
  'browser-whitelist-icon-rendered',
  '白名单图标在真实浏览器完成加载渲染',
  browserRelease?.whitelistIconRendered === true,
  `whitelistIconRendered=${browserRelease?.whitelistIconRendered ?? 'missing'}`,
);
addCheck(
  'browser-placeholder-no-request',
  '白名单外（含近似主机/端口/用户信息）图标占位且不发请求',
  typeof browserRelease?.placeholderHostNotRequested === 'string' && browserRelease.placeholderHostNotRequested.length > 0,
  `placeholderHostNotRequested=${browserRelease?.placeholderHostNotRequested ?? 'missing'}`,
);

// Playwright 规格全绿。
addCheck(
  'playwright-all-passed',
  'Playwright 全部 5 个真实浏览器规格通过（unexpected=0）',
  playwright?.stats?.unexpected === 0 && (playwright?.stats?.expected ?? 0) >= 5,
  `expected=${playwright?.stats?.expected ?? 'missing'} unexpected=${playwright?.stats?.unexpected ?? 'missing'}`,
);

const overallPassed = stageResults.every((stage) => stage.ok) && checks.every((check) => check.pass);
const finishedAt = new Date();

const verificationReport = {
  schema: 'gsb-verification-report/v1',
  generatedAt: finishedAt.toISOString(),
  startedAt: startedAt.toISOString(),
  durationMs: finishedAt.getTime() - startedAt.getTime(),
  environment: { node: process.version, platform: process.platform, cwd: root },
  overallPassed,
  stages: stageResults,
  thresholds: {
    minComments: 400,
    minRetention: 0.95,
    minCharAccuracy: 0.99,
    latencyStrictMs: 50,
    latencyRelaxedMs: 60,
    latencyTierByRetention: { '>=0.97': 50, '0.95-0.96': 60 },
    maxDistBytes: 40 * 1024 * 1024,
  },
  evidence: {
    corpus: corpus ? {
      commentCount: corpus.corpus?.commentCount,
      byCategory: corpus.corpus?.byCategory,
      legalStructureDenominator: corpus.corpus?.legalStructureDenominator,
      retention: corpus.retention ? { rate: corpus.retention.rate, numerator: corpus.retention.numerator, denominator: corpus.retention.denominator } : null,
      textFidelity: corpus.textFidelity ? { charAccuracy: corpus.textFidelity.charAccuracy, exactItems: corpus.textFidelity.exactItems, totalItems: corpus.textFidelity.totalItems } : null,
      icons: corpus.icons ? { total: corpus.icons.total, show: corpus.icons.show, placeholder: corpus.icons.placeholder, matchRate: corpus.icons.matchRate } : null,
    } : null,
    release: release ? {
      passed: release.passed,
      exposedCount: release.exposedCount,
      publishedComments: release.publishedComments ?? null,
      resourceScope: release.resourceScope ? {
        totalBytes: release.resourceScope.totalBytes,
        distMiB: Number((release.resourceScope.totalBytes / 1024 / 1024).toFixed(3)),
        fileCount: release.resourceScope.fileCount ?? (release.resourceScope.assetFiles?.length ?? null),
        entryReferences: release.resourceScope.entryReferences,
        externalHostsInArtifacts: release.resourceScope.externalHostsInArtifacts,
      } : null,
      excludedCategories: release.excludedCategories ?? null,
    } : null,
    browserSecurity: browserSecurity ? {
      commentCount: browserSecurity.commentCount,
      totalScriptExecutionEvents: browserSecurity.scriptExecution?.totalEvents,
      contentScriptElements: browserSecurity.scriptExecution?.contentScriptElements,
      contentAttributedEval: browserSecurity.scriptExecution?.initProbe?.evalCalls,
      contentAttributedFunction: browserSecurity.scriptExecution?.initProbe?.functionCalls,
      harnessProbeEval: browserSecurity.scriptExecution?.initProbe?.harnessEvalCalls,
      illegalHosts: browserSecurity.network?.illegalHosts,
      whitelistHostsRequested: browserSecurity.network?.requestedWhitelistHosts,
      retentionRate: browserSecurity.metrics?.retentionRate,
      textCharAccuracy: browserSecurity.metrics?.textCharAccuracy,
      exactItems: browserSecurity.metrics?.exactItems,
      iconMismatches: browserSecurity.metrics?.iconMismatches?.length,
      liveP95First200Ms: browserSecurity.livePopupLatencyMs?.p95First200,
    } : null,
    browserPerformance: browserPerformance ? {
      windowSize: browserPerformance.windowSize,
      tier: browserPerformance.tier,
      detachedBatchP95Ms: browserPerformance.detachedBatch?.p95,
      uiMetricP95Ms: browserPerformance.uiMetricP95Ms,
      livePopupP95Ms: browserPerformance.livePopupOpen?.p95,
      livePopupMaxMs: browserPerformance.livePopupOpen?.max,
      securityEvents: browserPerformance.securityEvents,
    } : null,
    browserRelease: browserRelease ?? null,
    playwright: playwright?.stats ? {
      expected: playwright.stats.expected,
      unexpected: playwright.stats.unexpected,
      flaky: playwright.stats.flaky,
      skipped: playwright.stats.skipped,
      durationMs: playwright.stats.duration,
    } : null,
  },
  checks,
};

writeFileSync(join(reportsDir, 'verification-report.json'), JSON.stringify(verificationReport, null, 2) + '\n');

const md = [];
md.push('# GSB 地图注释弹窗 · 总验收报告');
md.push('');
md.push(`- 生成时间：${verificationReport.generatedAt}`);
md.push(`- 总耗时：${(verificationReport.durationMs / 1000).toFixed(1)} s`);
md.push(`- 结论：**${overallPassed ? '全部通过 ✅' : '存在未通过闸门 ❌'}**`);
md.push('');
md.push('## 阶段');
md.push('');
md.push('| 阶段 | 结果 | 耗时 |');
md.push('| --- | --- | --- |');
for (const stage of stageResults) {
  md.push(`| ${stage.id} | ${stage.ok ? '通过' : `失败(exit=${stage.exitCode})`} | ${(stage.durationMs / 1000).toFixed(1)}s |`);
}
md.push('');
md.push('## 验收闸门');
md.push('');
md.push('| 闸门 | 结果 | 证据 |');
md.push('| --- | --- | --- |');
for (const check of checks) {
  md.push(`| ${check.label} | ${check.pass ? '✅' : '❌'} | \`${check.detail}\` |`);
}
md.push('');
md.push('> 明细见 `reports/verification-report.json`、`reports/browser-security-metrics.json`、');
md.push('> `reports/browser-performance.json`、`reports/browser-release-check.json`、');
md.push('> `reports/corpus-metrics.json` 与 `reports/release-scope-report.md`。');
writeFileSync(join(reportsDir, 'verification-report.md'), md.join('\n') + '\n');

banner('验收闸门汇总');
for (const check of checks) {
  process.stdout.write(`${check.pass ? '✅' : '❌'} ${check.id.padEnd(28)} ${check.detail}\n`);
}
process.stdout.write(`\n总体结论：${overallPassed ? 'ALL CHECKS PASSED' : 'VERIFICATION FAILED'}\n`);
process.stdout.write(`报告：reports/verification-report.json / reports/verification-report.md\n`);
process.exit(overallPassed ? 0 : 1);
