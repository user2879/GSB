import { spawn } from 'node:child_process';
import { existsSync, readdirSync } from 'node:fs';
import { mkdir, writeFile } from 'node:fs/promises';
import { homedir } from 'node:os';
import { dirname, join } from 'node:path';
import { chromium } from 'playwright';

const PORT = Number(process.env.TEST_PORT ?? 4187);
const BASE = `http://127.0.0.1:${PORT}/`;
const feedbackRoot = dirname(process.cwd());
const projectHome = dirname(feedbackRoot);
const results = [];

function discoverChromium() {
  const candidates = [
    process.env.CHROME_PATH,
    chromium.executablePath(),
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
  ].filter(Boolean);
  const cacheRoots = [
    join(homedir(), '.cache', 'ms-playwright'),
    join(projectHome, '.cache', 'ms-playwright'),
  ];
  const runtimeRoot = join(projectHome, '.feedback', 'runtime-home');
  if (existsSync(runtimeRoot)) {
    for (const directory of readdirSync(runtimeRoot)) cacheRoots.push(join(runtimeRoot, directory, '.cache', 'ms-playwright'));
  }
  for (const cacheRoot of cacheRoots) {
    if (!existsSync(cacheRoot)) continue;
    for (const directory of readdirSync(cacheRoot)) {
      if (!directory.startsWith('chromium-')) continue;
      candidates.push(join(cacheRoot, directory, 'chrome-linux64', 'chrome'));
    }
  }
  return candidates.find((candidate) => candidate && existsSync(candidate)) ?? '';
}

function discoverBrowserLibraries() {
  if (!existsSync(feedbackRoot)) return '';
  for (const directory of readdirSync(feedbackRoot)) {
    const candidate = join(feedbackRoot, directory, '.browser-libs', 'root', 'usr', 'lib', 'x86_64-linux-gnu');
    if (existsSync(join(candidate, 'libnspr4.so'))) return candidate;
  }
  return '';
}

const CHROME = discoverChromium();
const browserLibraries = discoverBrowserLibraries();
if (browserLibraries) {
  process.env.LD_LIBRARY_PATH = [browserLibraries, process.env.LD_LIBRARY_PATH].filter(Boolean).join(':');
}

function check(name, condition, detail = '') {
  results.push({ name, ok: Boolean(condition), detail });
  console.log(`${condition ? 'PASS' : 'FAIL'}  ${name}${detail ? ` — ${detail}` : ''}`);
}

function p95(values) {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * 0.95) - 1)];
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

async function waitForServer() {
  for (let attempt = 0; attempt < 80; attempt += 1) {
    try {
      const response = await fetch(BASE);
      if (response.ok) return;
    } catch {
      // Server is still starting.
    }
    await sleep(100);
  }
  throw new Error('静态服务未能启动');
}

async function waitReady(page) {
  await page.waitForSelector('#app[data-ready="true"]', { timeout: 15000 });
  await page.waitForSelector('.zone-board:not([hidden]) .pond', { timeout: 15000 });
}

async function switchView(page, periodId, zoneId) {
  await page.evaluate(async ({ periodId, zoneId }) => {
    await window.__nurseryApp.switchView(periodId, zoneId);
  }, { periodId, zoneId });
  await page.waitForFunction(
    ({ periodId, zoneId }) => {
      const root = document.querySelector('#app');
      return root?.dataset.viewReady === 'true' && root.dataset.currentPeriodId === periodId && root.dataset.currentZoneId === zoneId;
    },
    { periodId, zoneId },
    { timeout: 5000 },
  );
}

async function readView(page, periodId, zoneId) {
  return page.evaluate(({ periodId, zoneId }) => {
    const api = window.__nurseryApp;
    const data = api.data;
    const zone = data.zones.find((entry) => entry.id === zoneId);
    const period = data.periods.find((entry) => entry.id === periodId);
    const ponds = [...document.querySelectorAll('.zone-board:not([hidden]) .pond')].map((element) => {
      const pondId = element.dataset.pondId;
      const water = api.getWater(pondId, periodId);
      const stage = data.stages.find((entry) => entry.code === element.dataset.stageCode);
      return {
        pondId,
        periodId: element.dataset.periodId,
        waterState: element.dataset.waterState,
        healthClass: element.dataset.healthClass || null,
        healthCode: element.dataset.healthCode || null,
        healthName: element.dataset.healthName || null,
        missingCount: Number(element.dataset.missingCount),
        symbolState: element.dataset.symbolState,
        stageName: element.dataset.stageName,
        stageCaption: element.querySelector('.stage-caption')?.textContent ?? '',
        stageText: element.querySelector('.stage-state')?.textContent ?? '',
        waterText: element.querySelector('.water-label')?.textContent ?? '',
        label: element.getAttribute('aria-label') ?? '',
        expected: water,
        stageHasImage: Boolean(stage?.image),
      };
    });
    return {
      period: period ?? null,
      zone: zone ?? null,
      root: { ...document.querySelector('#app').dataset },
      periodLabel: document.querySelector('[data-role="current-period"]')?.textContent ?? '',
      zoneLabel: document.querySelector('[data-role="current-zone"]')?.textContent ?? '',
      ponds,
      counters: {
        normal: Number(document.querySelector('#app').dataset.normalCount),
        constant: Number(document.querySelector('#app').dataset.constantCount),
        missing: Number(document.querySelector('#app').dataset.missingCount),
      },
      visibleBoards: document.querySelectorAll('.zone-board:not([hidden])').length,
    };
  }, { periodId, zoneId });
}

function validateView(view) {
  const failures = [];
  if (!view.zone || !view.period) failures.push('视图缺少时段或池批次');
  if (view.visibleBoards !== 1) failures.push(`可见池区数为 ${view.visibleBoards}`);
  if (view.periodLabel !== `${view.period?.code} · ${view.period?.name}`) failures.push('当前时段标识不一致');
  if (view.zoneLabel !== `${view.zone?.code} · ${view.zone?.name}`) failures.push('当前池批次标识不一致');
  if (view.root.currentPeriodId !== view.period?.id || view.root.currentZoneId !== view.zone?.id) failures.push('根节点标识不一致');
  if (view.ponds.length !== view.zone?.pondIds.length) failures.push(`池数 ${view.ponds.length}/${view.zone?.pondIds.length}`);
  for (const pond of view.ponds) {
    const expected = pond.expected;
    if (!expected) {
      failures.push(`${pond.pondId} 缺少资料`);
      continue;
    }
    if (pond.periodId !== view.period?.id) failures.push(`${pond.pondId} 时段不同步`);
    if (pond.waterState !== expected.state) failures.push(`${pond.pondId} 水色状态 ${pond.waterState}/${expected.state}`);
    if ((pond.healthClass || null) !== (expected.healthClass === null ? null : String(expected.healthClass))) failures.push(`${pond.pondId} 色阶 ${pond.healthClass}/${expected.healthClass}`);
    if ((pond.healthCode || null) !== expected.healthCode) failures.push(`${pond.pondId} 色阶编号 ${pond.healthCode}/${expected.healthCode}`);
    if (pond.missingCount !== expected.missingCount) failures.push(`${pond.pondId} 缺测数 ${pond.missingCount}/${expected.missingCount}`);
    const expectedSymbol = pond.stageHasImage ? 'loaded' : 'missing';
    if (pond.symbolState !== expectedSymbol) failures.push(`${pond.pondId} 图样状态 ${pond.symbolState}/${expectedSymbol}`);
    if (!pond.stageHasImage && (!pond.stageCaption.includes(pond.stageName) || pond.stageText.includes('载入中'))) failures.push(`${pond.pondId} 缺图样状态未标出阶段名`);
    if (pond.waterState === 'missing' && pond.waterText !== '缺测') failures.push(`${pond.pondId} 缺测文字不符`);
    if (pond.waterState !== 'missing' && !pond.waterText.includes(expected.healthCode)) failures.push(`${pond.pondId} 色阶文字不符`);
  }
  const classified = view.counters.normal + view.counters.constant + view.counters.missing;
  if (classified !== view.ponds.length) failures.push(`分类计数 ${classified}/${view.ponds.length}`);
  return failures;
}

async function installLayoutShiftProbe(page) {
  await page.evaluate(() => {
    window.__shiftSum = 0;
    window.__shiftEntries = [];
    try {
      const observer = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (!entry.hadRecentInput) {
            window.__shiftSum += entry.value;
            window.__shiftEntries.push(entry.value);
          }
        }
      });
      observer.observe({ type: 'layout-shift', buffered: true });
    } catch {
      // Layout-shift API is not available in very old Chromium builds.
    }
  });
}

async function runSwitchSequence(page, data) {
  const sequence = [];
  for (let round = 0; round < 3; round += 1) {
    for (const period of data.periods) {
      const zone = data.zones[(period.sequence + round) % data.zones.length];
      sequence.push({ periodId: period.id, zoneId: zone.id });
    }
  }
  for (const item of sequence) await switchView(page, item.periodId, item.zoneId);
  return page.evaluate(() => window.__nurseryApp.metrics.switches.slice(-21));
}

async function geometrySnapshot(page, periodId, zoneId) {
  await switchView(page, periodId, zoneId);
  return page.evaluate(() => {
    const stage = document.querySelector('.board-stage').getBoundingClientRect();
    return {
      stage: { width: stage.width, height: stage.height },
      ponds: [...document.querySelectorAll('.zone-board:not([hidden]) .pond')].map((pond) => {
        const pondRect = pond.getBoundingClientRect();
        const code = pond.querySelector('.pond-code').getBoundingClientRect();
        return {
          id: pond.dataset.pondId,
          left: (pondRect.left - stage.left) / stage.width,
          top: (pondRect.top - stage.top) / stage.height,
          width: pondRect.width / stage.width,
          height: pondRect.height / stage.height,
          codeX: (code.left - pondRect.left) / pondRect.width,
          codeY: (code.top - pondRect.top) / pondRect.height,
          inside: code.left >= pondRect.left - 0.01 && code.right <= pondRect.right + 0.01 && code.top >= pondRect.top - 0.01 && code.bottom <= pondRect.bottom + 0.01,
        };
      }),
    };
  });
}

async function main() {
  if (!existsSync(CHROME)) throw new Error(`Chromium 不存在：${CHROME}。请设置 CHROME_PATH。`);
  const server = spawn(process.execPath, ['scripts/serve.mjs'], {
    env: { ...process.env, PORT: String(PORT) },
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  server.stderr.on('data', (chunk) => process.stderr.write(chunk));

  const browser = await chromium.launch({
    headless: true,
    executablePath: CHROME,
    args: ['--disable-dev-shm-usage', '--no-sandbox'],
  });

  try {
    await waitForServer();
    const context = await browser.newContext({ viewport: { width: 1400, height: 900 }, deviceScaleFactor: 1 });
    const page = await context.newPage();
    const consoleErrors = [];
    const responses = [];
    const externalRequests = [];
    page.on('console', (message) => {
      if (message.type() === 'error') consoleErrors.push(message.text());
    });
    page.on('pageerror', (error) => consoleErrors.push(String(error)));
    page.on('response', (response) => {
      const url = new URL(response.url());
      if (url.origin !== new URL(BASE).origin) externalRequests.push(response.url());
      responses.push({ path: url.pathname, status: response.status(), type: response.request().resourceType() });
    });

    await page.goto(BASE, { waitUntil: 'domcontentloaded' });
    await waitReady(page);
    await mkdir('artifacts', { recursive: true });
    await page.screenshot({ path: 'artifacts/observation-1400.png', fullPage: true });
    const data = await page.evaluate(() => window.__nurseryApp.data);
    const initialAssetSnapshot = await page.evaluate(() => window.__nurseryApp.assetSnapshot());
    const initialAssetResponses = responses.filter((entry) => entry.path.startsWith('/assets/') || entry.path.startsWith('/data/'));

    check('首屏无控制台错误', consoleErrors.length === 0, consoleErrors.join(' | '));
    check('首屏无外部网络请求', externalRequests.length === 0, externalRequests.join(' | '));
    check('网格底图与全部阶段图样已单次装载', initialAssetSnapshot.requestCount === 7 && initialAssetSnapshot.repeatRequestCount === 0, `${initialAssetSnapshot.requestCount} requests`);
    check('默认显示最新时段和首个池批次', await page.evaluate(() => {
      const root = document.querySelector('#app');
      return root.dataset.currentPeriodId === 'T07' && root.dataset.currentZoneId === 'ZA';
    }));
    check('DOM 中没有横向溢出', await page.evaluate(() => document.documentElement.scrollWidth === innerWidth && document.documentElement.scrollHeight === innerHeight));

    let firstViewFailures = [];
    for (const period of data.periods) {
      for (const zone of data.zones) {
        await switchView(page, period.id, zone.id);
        const view = await readView(page, period.id, zone.id);
        firstViewFailures.push(...validateView(view).map((failure) => `${period.code}/${zone.code}: ${failure}`));
      }
    }
    check('全部时段 × 池批次的池号、阶段与色阶一致', firstViewFailures.length === 0, firstViewFailures.slice(0, 8).join(' | '));

    const repeatPairs = [
      ['T01', 'ZB'],
      ['T07', 'ZA'],
      ['T03', 'ZF'],
      ['T01', 'ZB'],
    ];
    const repeatSnapshots = [];
    for (const [periodId, zoneId] of repeatPairs) {
      await switchView(page, periodId, zoneId);
      repeatSnapshots.push(await readView(page, periodId, zoneId));
    }
    check('往返回看后单池池区一致性保持', validateView(repeatSnapshots[2]).length === 0, validateView(repeatSnapshots[2]).join(' | '));
    check('往返回看后同一视图完全一致', JSON.stringify(repeatSnapshots[0].ponds) === JSON.stringify(repeatSnapshots[3].ponds));

    const singlePeriodChecks = await page.evaluate(async () => {
      const results = [];
      const snapshot = async (periodId) => {
        await window.__nurseryApp.switchView(periodId, 'ZC');
        const pond = document.querySelector('.zone-board:not([hidden]) .pond[data-pond-code="C-07"]');
        return pond ? { periodId: pond.dataset.periodId, water: pond.dataset.waterState, health: pond.dataset.healthClass, label: pond.querySelector('.water-label')?.textContent } : null;
      };
      results.push(await snapshot('T04'));
      results.push(await snapshot('T05'));
      return results;
    });
    check('仅一个时段有样本的池在无样本时段显示缺测', singlePeriodChecks[0]?.water === 'missing' && singlePeriodChecks[0]?.health === '');
    check('仅一个时段有样本的池在有样本时段按资料显示', singlePeriodChecks[1]?.water !== 'missing' && Boolean(singlePeriodChecks[1]?.health));

    const missingAndConstant = await page.evaluate(async () => {
      await window.__nurseryApp.switchView('T02', 'ZB');
      const missing = document.querySelector('.zone-board:not([hidden]) .pond[data-pond-id="ZB-P03"]');
      await window.__nurseryApp.switchView('T07', 'ZA');
      const constant = document.querySelector('.zone-board:not([hidden]) .pond[data-pond-id="ZA-P08"]');
      const gap = document.querySelector('.zone-board:not([hidden]) .pond[data-pond-id="ZA-P04"]');
      return {
        missing: { state: missing?.dataset.waterState, health: missing?.dataset.healthClass, text: missing?.querySelector('.water-label')?.textContent },
        constant: { state: constant?.dataset.waterState, ratio: constant?.dataset.constantRatio, badge: constant?.querySelector('.pond-badge')?.textContent },
        gap: { state: gap?.dataset.waterState, missingCount: gap?.dataset.missingCount, badge: gap?.querySelector('.gap-badge')?.textContent, hidden: gap?.querySelector('.gap-badge')?.hidden },
      };
    });
    check('整段缺测池不进入任何健康色阶', missingAndConstant.missing.state === 'missing' && !missingAndConstant.missing.health && missingAndConstant.missing.text === '缺测');
    check('连续同值池以恒值样式呈现', missingAndConstant.constant.state === 'constant' && Number(missingAndConstant.constant.ratio) >= 0.75 && missingAndConstant.constant.badge === '恒值');
    check('部分缺测段可直接分辨', missingAndConstant.gap.state !== 'missing' && Number(missingAndConstant.gap.missingCount) > 0 && !missingAndConstant.gap.hidden && missingAndConstant.gap.badge.includes('缺测段'));

    await page.selectOption('#period-select', 'T03');
    await page.waitForFunction(() => document.querySelector('#app')?.dataset.viewReady === 'true' && document.querySelector('#app')?.dataset.currentPeriodId === 'T03');
    await page.selectOption('#zone-select', 'ZD');
    await page.waitForFunction(() => document.querySelector('#app')?.dataset.viewReady === 'true' && document.querySelector('#app')?.dataset.currentZoneId === 'ZD');
    const interactiveView = await readView(page, 'T03', 'ZD');
    check('时段与池批次控件可直接切换并同步标识', validateView(interactiveView).length === 0, validateView(interactiveView).join(' | '));

    await installLayoutShiftProbe(page);
    const wideSwitches = await runSwitchSequence(page, data);
    const wideDurations = wideSwitches.map((entry) => entry.duration);
    const finalSnapshot = await page.evaluate(() => window.__nurseryApp.assetSnapshot());
    const finalAssetResponses = responses.filter((entry) => entry.path.startsWith('/assets/') || entry.path.startsWith('/data/'));
    const additionalAssetResponses = finalAssetResponses.length - initialAssetResponses.length;
    const heap = await page.evaluate(() => performance.memory?.usedJSHeapSize ?? 0);
    const longTasks = await page.evaluate(() => window.__nurseryApp.metrics.longTasks.filter((entry) => entry.startTime >= window.__nurseryApp.metrics.initialReadyAt));
    const wideCls = await page.evaluate(() => window.__shiftSum || 0);

    check('全部时段与池批次已遍历', new Set(data.periods.map((entry) => entry.id)).size === data.periods.length && new Set(data.zones.map((entry) => entry.id)).size === data.zones.length);
    check('回看已取得图样不产生重复请求', finalSnapshot.repeatRequestCount === 0 && additionalAssetResponses === 0, `${additionalAssetResponses} 次额外图样请求`);
    check('首屏后图样传输增量为 0', finalSnapshot.requestCount === initialAssetSnapshot.requestCount && additionalAssetResponses === 0);
    check('切换耗时 P95 不超过 400 ms', p95(wideDurations) <= 400, `${p95(wideDurations).toFixed(2)} ms`);
    check('切换未产生超过 250 ms 的主线程长任务', longTasks.every((entry) => entry.duration <= 250), longTasks.map((entry) => entry.duration.toFixed(1)).join(','));
    check('常驻 JS 堆不超过 200 MiB', heap <= 200 * 1024 * 1024, `${(heap / 1024 / 1024).toFixed(1)} MiB`);
    check('切换期间累计布局位移不超过 0.02', wideCls <= 0.02, wideCls.toFixed(5));

    const narrowContext = await browser.newContext({ viewport: { width: 480, height: 900 }, deviceScaleFactor: 1 });
    const narrow = await narrowContext.newPage();
    await narrow.goto(BASE, { waitUntil: 'domcontentloaded' });
    await waitReady(narrow);
    await narrow.screenshot({ path: 'artifacts/observation-480.png', fullPage: true });
    await installLayoutShiftProbe(narrow);
    const narrowSwitches = await runSwitchSequence(narrow, data);
    const narrowDurations = narrowSwitches.map((entry) => entry.duration);
    const narrowLongTasks = await narrow.evaluate(() => window.__nurseryApp.metrics.longTasks.filter((entry) => entry.startTime >= window.__nurseryApp.metrics.initialReadyAt));
    const narrowCls = await narrow.evaluate(() => window.__shiftSum || 0);
    const narrowOverflow = await narrow.evaluate(() => document.documentElement.scrollWidth !== innerWidth || document.documentElement.scrollHeight !== innerHeight);

    const narrowClipping = [];
    for (const zone of data.zones) {
      await switchView(narrow, 'T07', zone.id);
      const clipped = await narrow.evaluate(() => [...document.querySelectorAll('.zone-board:not([hidden]) .pond')].filter((pond) => {
        const pondRect = pond.getBoundingClientRect();
        const code = pond.querySelector('.pond-code').getBoundingClientRect();
        return code.left < pondRect.left - 0.01 || code.right > pondRect.right + 0.01 || code.top < pondRect.top - 0.01 || code.bottom > pondRect.bottom + 0.01;
      }).map((pond) => pond.dataset.pondCode));
      narrowClipping.push(...clipped);
    }

    const wideGeometry = await geometrySnapshot(page, 'T07', 'ZA');
    const narrowGeometry = await geometrySnapshot(narrow, 'T07', 'ZA');
    let maxRelativeDelta = 0;
    for (const widePond of wideGeometry.ponds) {
      const narrowPond = narrowGeometry.ponds.find((entry) => entry.id === widePond.id);
      if (!narrowPond) continue;
      maxRelativeDelta = Math.max(
        maxRelativeDelta,
        Math.abs(widePond.left - narrowPond.left),
        Math.abs(widePond.top - narrowPond.top),
        Math.abs(widePond.width - narrowPond.width),
        Math.abs(widePond.height - narrowPond.height),
        Math.abs(widePond.codeX - narrowPond.codeX),
        Math.abs(widePond.codeY - narrowPond.codeY),
      );
    }
    const maxPixelDelta = maxRelativeDelta * Math.max(wideGeometry.stage.width, wideGeometry.stage.height);

    const wideP95 = p95(wideDurations);
    const narrowP95 = p95(narrowDurations);
    const wideLongMax = Math.max(0, ...longTasks.map((entry) => entry.duration));
    const narrowLongMax = Math.max(0, ...narrowLongTasks.map((entry) => entry.duration));
    const p95Increase = wideP95 > 0 ? narrowP95 / wideP95 : 1;
    const longTaskIncrease = wideLongMax > 0 ? narrowLongMax / wideLongMax : 1;
    check('窄视口无横向溢出', !narrowOverflow);
    check('窄视口池号标注均在网格可见范围内', narrowClipping.length === 0, narrowClipping.slice(0, 8).join(','));
    check('两视口网格与池号相对位置偏差不超过 2 px', maxPixelDelta <= 2, `${maxPixelDelta.toFixed(3)} px`);
    check('窄视口切换 P95 增幅不超过 30%', p95Increase <= 1.3, `${(p95Increase * 100 - 100).toFixed(1)}%`);
    check('窄视口最长主线程任务增幅不超过 30%', longTaskIncrease <= 1.3, `${(longTaskIncrease * 100 - 100).toFixed(1)}%`);
    check('窄视口切换期间累计布局位移不超过 0.02', narrowCls <= 0.02, narrowCls.toFixed(5));

    const pendingContext = await browser.newContext({ viewport: { width: 1400, height: 900 }, deviceScaleFactor: 1 });
    const pendingPage = await pendingContext.newPage();
    await pendingPage.route('**/stage-01-egg.svg', async (route) => {
      await sleep(900);
      await route.continue();
    });
    await pendingPage.goto(BASE, { waitUntil: 'domcontentloaded' });
    await pendingPage.waitForSelector('.pond[data-symbol-state="pending"]', { timeout: 5000 });
    const pendingState = await pendingPage.evaluate(() => ({
      text: document.querySelector('.pond[data-symbol-state="pending"] .stage-state')?.textContent ?? '',
      overlayHidden: document.querySelector('.loading-overlay')?.hidden ?? false,
    }));
    await waitReady(pendingPage);
    const symbolStates = await pendingPage.evaluate(() => ({
      loaded: document.querySelector('.zone-board:not([hidden]) .pond[data-stage-code="S1"]')?.dataset.symbolState,
      missing: document.querySelector('.zone-board:not([hidden]) .pond[data-stage-code="S7"]')?.dataset.symbolState,
      missingCaption: document.querySelector('.zone-board:not([hidden]) .pond[data-stage-code="S7"] .stage-caption')?.textContent,
      missingText: document.querySelector('.zone-board:not([hidden]) .pond[data-stage-code="S7"] .stage-state')?.textContent,
    }));
    check('图样载入中状态可识别', pendingState.text.includes('载入中') && pendingState.overlayHidden, pendingState.text);
    check('资料确实缺图样时显示阶段名而非等待状态', symbolStates.loaded === 'loaded' && symbolStates.missing === 'missing' && symbolStates.missingCaption.includes('变态期') && !symbolStates.missingText.includes('载入中'));
    check('最终页面无控制台错误', consoleErrors.length === 0, consoleErrors.join(' | '));

    const failed = results.filter((entry) => !entry.ok);
    console.log(`\n${results.length - failed.length}/${results.length} checks passed`);
    console.log(`wide P95 ${wideP95.toFixed(2)} ms · narrow P95 ${narrowP95.toFixed(2)} ms · heap ${(heap / 1024 / 1024).toFixed(1)} MiB · asset bytes ${initialAssetSnapshot.responseBytes}`);
    await writeFile('artifacts/acceptance-report.json', JSON.stringify({
      checkedAt: new Date().toISOString(),
      viewport: { wide: '1400x900', narrow: '480x900' },
      checks: results,
      metrics: {
        wideP95Ms: wideP95,
        narrowP95Ms: narrowP95,
        longestMainThreadTaskMs: wideLongMax,
        narrowLongestMainThreadTaskMs: narrowLongMax,
        jsHeapMiB: heap / 1024 / 1024,
        cumulativeLayoutShiftWide: wideCls,
        cumulativeLayoutShiftNarrow: narrowCls,
        maxGridLabelDeltaPx: maxPixelDelta,
        initialPatternRequests: initialAssetSnapshot.requestCount,
        initialPatternBytes: initialAssetSnapshot.responseBytes,
        additionalPatternRequests: additionalAssetResponses,
        repeatPatternRequests: finalSnapshot.repeatRequestCount,
      },
    }, null, 2));
    if (failed.length) {
      for (const entry of failed) console.error(`FAILED: ${entry.name} ${entry.detail}`);
      process.exitCode = 1;
    }

    await pendingContext.close();
    await narrowContext.close();
    await context.close();
  } finally {
    await browser.close().catch(() => undefined);
    server.kill('SIGTERM');
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
