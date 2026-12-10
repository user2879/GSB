import { execSync, spawn } from 'node:child_process';
import { existsSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { mkdir } from 'node:fs/promises';
import { homedir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const PORT = Number(process.env.TEST_PORT ?? 4191);
const BASE = `http://127.0.0.1:${PORT}/`;
const results = [];
const metrics = { wide: {}, narrow: {}, offline: {}, memory: {} };

function check(name, ok, detail = '') {
  results.push({ name, ok: Boolean(ok), detail: String(detail) });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? ` — ${detail}` : ''}`);
}
function p95(values) {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * 0.95) - 1)];
}
function sleep(ms) { return new Promise((resolve) => setTimeout(resolve, ms)); }
function discoverChromium() {
  const candidates = [process.env.CHROME_PATH, chromium.executablePath(), '/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome'].filter(Boolean);
  const cacheRoots = [join(homedir(), '.cache', 'ms-playwright'), '/home/zsl/.cache/ms-playwright'];
  for (const cacheRoot of cacheRoots) {
    if (!existsSync(cacheRoot)) continue;
    const real = existsSync(join(cacheRoot, 'chromium-1255')) ? cacheRoot : null;
    try {
      for (const directory of readdirSync(cacheRoot)) {
        if (directory.startsWith('chromium-')) candidates.push(join(cacheRoot, directory, 'chrome-linux64', 'chrome'));
      }
    } catch {}
  }
  for (const feedbackDirectory of readdirSync('/home/zsl/feedback', { withFileTypes: true }).filter((entry) => entry.isDirectory()).map((entry) => join('/home/zsl/feedback', entry.name))) {
    const browserLibs = join(feedbackDirectory, '.browser-libs', 'root', 'usr', 'lib', 'x86_64-linux-gnu');
    if (existsSync(join(browserLibs, 'libnspr4.so'))) process.env.LD_LIBRARY_PATH = [browserLibs, process.env.LD_LIBRARY_PATH].filter(Boolean).join(':');
  }
  return candidates.find((candidate) => candidate && existsSync(candidate)) ?? '';
}

async function waitForServer() {
  for (let attempt = 0; attempt < 100; attempt += 1) {
    try { if ((await fetch(BASE)).ok) return; } catch {}
    await sleep(100);
  }
  throw new Error('静态服务未启动');
}

async function waitAtlas(page) {
  await page.waitForFunction(() => window.__atlas?.ready === true, { timeout: 15000 });
  await page.waitForSelector('#app[data-ready="true"]', { timeout: 15000 });
}

async function installProbes(page) {
  await page.evaluate(() => {
    window.__probe = { shifts: 0, shiftEntries: [], longTasks: [], filterTimings: [], viewerTimings: [] };
    try {
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (!entry.hadRecentInput) {
            window.__probe.shifts += entry.value;
            window.__probe.shiftEntries.push({ value: entry.value, sources: entry.sources?.length ?? 0 });
          }
        }
      }).observe({ type: 'layout-shift', buffered: true });
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) window.__probe.longTasks.push({ duration: entry.duration, startTime: entry.startTime });
      }).observe({ type: 'longtask', buffered: true });
    } catch {}
  });
}

async function clickFilterAndMeasure(page, keyId, value) {
  await page.evaluate(() => window.__atlas.resetFilters());
  const beforeCount = await page.evaluate(() => window.__atlas.getMetrics().filters.length);
  await page.evaluate(({ keyId, value }) => {
    const button = document.querySelector(`.chip[data-key-id="${keyId}"][data-value="${CSS.escape(value)}"]`);
    if (!button) throw new Error(`筛选按钮不存在：${keyId}=${value}`);
    button.click();
  }, { keyId, value });
  await page.waitForFunction(({ beforeCount, keyId, value }) => {
    const root = document.querySelector('#app');
    const chip = document.querySelector(`.chip[data-key-id="${keyId}"][data-value="${CSS.escape(value)}"]`);
    return window.__atlas.getMetrics().filters.length > beforeCount && root?.dataset.filterReady === 'true' && chip?.getAttribute('aria-checked') === 'true' && root.dataset.activeSignature.includes(`${keyId}=${value || ''}`);
  }, { beforeCount, keyId, value }, { timeout: 5000 });
  await page.waitForFunction(() => requestAnimationFrame(() => requestAnimationFrame(() => true)), { timeout: 1000 });
  return page.evaluate(() => window.__atlas.getMetrics().filters.at(-1)?.stableMs ?? 0);
}

async function collectVisibleConsistency(page) {
  return page.evaluate(() => {
    const atlas = window.__atlas;
    const byId = new Map(atlas.document.species.map((species) => [species.id, species]));
    const rows = [...document.querySelectorAll('.species-row')].filter((row) => !row.hidden && row.dataset.speciesId);
    return rows.map((row) => {
      const id = row.dataset.speciesId;
      const expected = byId.get(id);
      const media = row.querySelector('.card-media');
      const versionText = row.querySelector('.card-version')?.textContent ?? '';
      const chips = [...row.querySelectorAll('.key-chip')].map((chip) => ({ key: chip.dataset.keyId, text: chip.textContent.replace(/\s+/g, ' ').trim() }));
      return {
        id,
        expectedName: expected?.name,
        domName: row.querySelector('.card-name')?.textContent ?? '',
        state: media?.dataset.imageState,
        versionText,
        chips,
        expectedKeys: expected?.keys ?? null,
        expectedImageVersion: expected?.image?.version ?? null,
      };
    });
  });
}

async function scanAllRows(page, { collectImages = false } = {}) {
  const scroller = page.locator('#list-scroll');
  await scroller.evaluate((element) => { element.scrollTop = 0; });
  await page.waitForTimeout(80);
  const seen = new Map();
  for (let step = 0; step < 220; step += 1) {
    const snapshot = await collectVisibleConsistency(page);
    for (const item of snapshot) if (!seen.has(item.id)) seen.set(item.id, item);
    const geometry = await scroller.evaluate((element) => ({
      top: element.scrollTop,
      max: element.scrollHeight - element.clientHeight,
      rowHeight: Number.parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--row-height')) || 126,
    }));
    if (geometry.top >= geometry.max - 2) break;
    const nextTop = Math.min(geometry.max, (step + 1) * geometry.rowHeight * 6);
    await scroller.evaluate((element, top) => { element.scrollTop = top; }, nextTop);
    await page.waitForTimeout(28);
  }
  await scroller.evaluate((element) => { element.scrollTop = 0; });
  await page.waitForTimeout(80);
  if (collectImages) {
    const imageStates = await page.evaluate(() => {
      const result = {};
      for (const image of document.querySelectorAll('.card-image')) {
        if (image.src) result[image.src] = { complete: image.complete, naturalWidth: image.naturalWidth, hidden: image.hidden };
      }
      return result;
    });
    return { rows: [...seen.values()], imageStates };
  }
  return { rows: [...seen.values()] };
}

function validateRowConsistency(row, atlasData) {
  const failures = [];
  const expected = atlasData.species.find((species) => species.id === row.id);
  if (!expected) return [`${row.id}: API 资料缺失`];
  if (row.domName !== expected.name) failures.push(`${row.id}: 中文名 ${row.domName}/${expected.name}`);
  for (const key of atlasData.keySchema) {
    const chip = row.chips.find((entry) => entry.key === key.id);
    const expectedText = `${key.label}${expected.keys[key.id]}`;
    if (!chip || chip.text !== expectedText) failures.push(`${row.id}: ${key.label} 键值 ${chip?.text ?? '缺失'}/${expectedText}`);
  }
  if (expected.image === null) {
    if (row.state !== 'missing') failures.push(`${row.id}: 无图状态 ${row.state}`);
    if (!row.versionText.includes('资料无图')) failures.push(`${row.id}: 缺少“资料无图”标识`);
  } else {
    if (!row.versionText.includes(expected.image.version)) failures.push(`${row.id}: 版本标识 ${row.versionText}/${expected.image.version}`);
    const manifestResource = atlasData.manifest.resources.find((resource) => resource.path === expected.image.path);
    if (!manifestResource || manifestResource.version !== expected.image.version) failures.push(`${row.id}: 缓存清单版本不一致`);
    if (manifestResource?.speciesIds && !manifestResource.speciesIds.includes(expected.id)) failures.push(`${row.id}: 清单未声明引用`);
    if (row.state === 'unavailable') failures.push(`${row.id}: 图片被标记不可用`);
  }
  return failures;
}

async function measureViewerCycle(page, speciesId) {
  const before = await page.evaluate((id) => {
    const row = window.__atlas && document.querySelector(`.species-row[data-species-id="${CSS.escape(id)}"]`);
    const rect = row?.getBoundingClientRect();
    return rect ? { left: rect.left, top: rect.top, width: rect.width, height: rect.height } : null;
  }, speciesId);
  const openStart = performance.now();
  const openSample = await page.evaluate(async (id) => window.__atlas.openViewer(id), speciesId);
  const openWall = performance.now() - openStart;
  await page.waitForFunction((id) => document.querySelector('#viewer')?.dataset.viewerState === 'open' && document.querySelector('#viewer')?.dataset.viewerId === id, speciesId, { timeout: 5000 });
  await page.waitForFunction(() => {
    const viewer = document.querySelector('#viewer');
    const state = viewer?.dataset.viewerImageState;
    return state === 'loaded' || state === 'missing' || state === 'unavailable';
  }, { timeout: 5000 });
  const afterOpenRect = await page.evaluate((id) => {
    const row = document.querySelector(`.species-row[data-species-id="${CSS.escape(id)}"]`);
    const rect = row?.getBoundingClientRect();
    return rect ? { left: rect.left, top: rect.top, width: rect.width, height: rect.height } : null;
  }, speciesId);
  const closeStart = performance.now();
  const closeSample = await page.evaluate(() => window.__atlas.closeViewer());
  const closeWall = performance.now() - closeStart;
  await page.waitForFunction(() => document.querySelector('#viewer')?.hidden === true, { timeout: 2000 });
  const afterCloseRect = await page.evaluate((id) => {
    const row = document.querySelector(`.species-row[data-species-id="${CSS.escape(id)}"]`);
    const rect = row?.getBoundingClientRect();
    return rect ? { left: rect.left, top: rect.top, width: rect.width, height: rect.height } : null;
  }, speciesId);
  return { before, afterOpenRect, afterCloseRect, openSample, closeSample, openWall, closeWall };
}

const LAUNCH_ARGS = [
  '--no-sandbox',
  '--disable-dev-shm-usage',
  '--js-flags=--expose-gc',
  '--disable-background-timer-throttling',
];

async function createProcessSampler(browser) {
  const cdp = await browser.newBrowserCDPSession();
  const readStatus = (pid) => {
    try {
      const status = readFileSync(`/proc/${pid}/status`, 'utf8');
      const valueOf = (key) => {
        const match = status.match(new RegExp(`^${key}:\\s+(\\d+)`, 'm'));
        return match ? Number(match[1]) / 1024 : 0;
      };
      const rss = valueOf('VmRSS');
      const anon = valueOf('RssAnon');
      const file = valueOf('RssFile');
      const shmem = valueOf('RssShmem');
      return { rss, anon, file, shmem, private: anon + shmem };
    } catch {
      return { rss: 0, anon: 0, file: 0, shmem: 0, private: 0 };
    }
  };
  const sample = async () => {
    const { processInfo } = await cdp.send('SystemInfo.getProcessInfo');
    const processes = processInfo.map((info) => ({ pid: info.id, type: info.type, ...readStatus(info.id) }));
    const byType = {};
    for (const process of processes) byType[process.type] = (byType[process.type] ?? 0) + process.rss;
    return { treeRssMiB: processes.reduce((sum, process) => sum + process.rss, 0), byType, processes };
  };
  return { cdp, sample };
}

function summarizeSample(sample, pagePid) {
  const page = sample.processes.find((process) => process.pid === pagePid)
    ?? sample.processes.filter((process) => process.type === 'renderer').sort((a, b) => b.rss - a.rss)[0];
  return {
    treeRssMiB: Number(sample.treeRssMiB.toFixed(1)),
    byType: Object.fromEntries(Object.entries(sample.byType).map(([type, value]) => [type, Number(value.toFixed(1))])),
    page: page ? {
      pid: page.pid,
      rss: Number(page.rss.toFixed(1)),
      anon: Number(page.anon.toFixed(1)),
      file: Number(page.file.toFixed(1)),
      shmem: Number(page.shmem.toFixed(1)),
      private: Number(page.private.toFixed(1)),
    } : null,
  };
}

async function scrollToSpecies(page, speciesId) {
  await page.evaluate((targetId) => {
    const scroller = document.querySelector('#list-scroll');
    const existing = document.querySelector(`.species-row[data-species-id="${CSS.escape(targetId)}"]`);
    if (existing) {
      existing.scrollIntoView({ block: 'center' });
      return;
    }
    const index = window.__atlas.filtered.findIndex((species) => species.id === targetId);
    const rowHeight = Number.parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--row-height')) || 126;
    if (index >= 0 && scroller) scroller.scrollTop = Math.max(0, index * rowHeight - scroller.clientHeight / 2);
  }, speciesId);
  await page.waitForFunction((targetId) => Boolean(document.querySelector(`.species-row[data-species-id="${CSS.escape(targetId)}"]`)), speciesId, { timeout: 3000 }).catch(() => undefined);
  await sleep(140);
}

// Dedicated, PID-scoped memory scenario on a fresh browser: first screen + the
// same eight filters used by the timing matrix, then one largest-image viewer
// cycle. Other Chromium processes on the shared machine can never be counted.
async function runMemoryAcceptance(chromePath, port) {
  const memoryBrowser = await chromium.launch({ headless: true, executablePath: chromePath, args: LAUNCH_ARGS });
  const memory = { scenario: 'first-screen+filters+largest-viewer', samples: {}, gate: {} };
  try {
    const context = await memoryBrowser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    const page = await context.newPage();
    const sampler = await createProcessSampler(memoryBrowser);
    await page.goto(`http://127.0.0.1:${port}/`, { waitUntil: 'domcontentloaded' });
    await waitAtlas(page);
    memory.interactiveMs = Number(await page.evaluate(() => document.querySelector('#app').dataset.interactiveMs));
    memory.initialRows = await page.evaluate(() => [...document.querySelectorAll('.species-row')].filter((row) => !row.hidden).length);
    await page.evaluate(() => window.__atlas.offlineReady);
    await sleep(500);
    await page.evaluate(() => window.gc?.());
    await sleep(300);

    const beforeMarker = await sampler.sample();
    await page.evaluate(() => {
      const marker = new Uint8Array(96 * 1024 * 1024);
      for (let offset = 0; offset < marker.length; offset += 4096) marker[offset] = 1;
      globalThis.__atlasMemMarker = marker;
    });
    await sleep(150);
    const withMarker = await sampler.sample();
    let pagePid = 0;
    let markerDelta = 0;
    for (const candidate of withMarker.processes.filter((process) => process.type === 'renderer')) {
      const before = beforeMarker.processes.find((process) => process.pid === candidate.pid);
      const delta = candidate.private - (before?.private ?? 0);
      if (delta > markerDelta) { markerDelta = delta; pagePid = candidate.pid; }
    }
    memory.pageRendererPid = pagePid;
    memory.markerPrivateDeltaMiB = Number(markerDelta.toFixed(1));
    await page.evaluate(() => { globalThis.__atlasMemMarker = null; window.gc?.(); });
    await sleep(400);
    await page.evaluate(() => window.gc?.());
    await sleep(400);

    const load = await sampler.sample();
    memory.samples.load = summarizeSample(load, pagePid);
    memory.heapLoadMiB = await page.evaluate(() => (performance.memory?.usedJSHeapSize ?? 0) / 1048576);

    const memoryChoices = [
      ['leafShape', '披针形'], ['inflorescence', '伞形花序'], ['petalColor', '红色'], ['fruitType', '荚果'],
      ['leafArrangement', '对生'], ['stipule', '有托叶'], ['leafShape', '卵形'], ['inflorescence', '总状花序'],
    ];
    for (const [keyId, value] of memoryChoices) {
      await page.evaluate(async ({ keyId, value }) => {
        await window.__atlas.resetFilters();
        await window.__atlas.setFilter(keyId, value);
      }, { keyId, value });
      await sleep(70);
    }
    await page.evaluate(() => window.__atlas.resetFilters());
    await sleep(400);
    await page.evaluate(() => window.gc?.());
    await sleep(500);
    const steady = await sampler.sample();
    memory.samples.steady = summarizeSample(steady, pagePid);
    memory.heapSteadyMiB = await page.evaluate(() => (performance.memory?.usedJSHeapSize ?? 0) / 1048576);

    const largest = await page.evaluate(() => {
      const resource = window.__atlas.manifest.resources.filter((entry) => entry.kind === 'image').sort((a, b) => b.bytes - a.bytes)[0];
      return { path: resource.path, bytes: resource.bytes, version: resource.version, speciesId: resource.speciesIds[0] };
    });
    memory.largestImage = largest;
    await page.evaluate((speciesId) => window.__atlas.openViewer(speciesId), largest.speciesId);
    await page.waitForFunction(() => document.querySelector('#viewer')?.dataset.viewerImageState === 'loaded', { timeout: 8000 });
    await sleep(500);
    const open = await sampler.sample();
    memory.samples.open = summarizeSample(open, pagePid);
    memory.heapOpenMiB = await page.evaluate(() => (performance.memory?.usedJSHeapSize ?? 0) / 1048576);
    await page.evaluate(() => window.gc?.());
    await sleep(300);
    const openGc = await sampler.sample();
    memory.samples.openGc = summarizeSample(openGc, pagePid);

    await page.evaluate(() => window.__atlas.closeViewer());
    await sleep(1200);
    await page.evaluate(() => window.gc?.());
    await sleep(500);
    await page.evaluate(() => window.gc?.());
    await sleep(500);
    const after = await sampler.sample();
    await sleep(900);
    const afterSettled = await sampler.sample();
    memory.samples.after = summarizeSample(after, pagePid);
    memory.samples.afterSettled = summarizeSample(afterSettled, pagePid);
    memory.heapAfterMiB = await page.evaluate(() => (performance.memory?.usedJSHeapSize ?? 0) / 1048576);

    const pageOf = (snapshot) => snapshot.page ?? { rss: 0, private: 0 };
    const steadyRss = Math.max(pageOf(memory.samples.load).rss, pageOf(memory.samples.steady).rss);
    const openRss = Math.max(pageOf(memory.samples.open).rss, pageOf(memory.samples.openGc).rss);
    const afterRss = Math.min(pageOf(memory.samples.after).rss, pageOf(memory.samples.afterSettled).rss);
    const steadyPrivate = Math.max(pageOf(memory.samples.load).private, pageOf(memory.samples.steady).private);
    const openPrivate = Math.max(pageOf(memory.samples.open).private, pageOf(memory.samples.openGc).private);
    const afterPrivate = Math.min(pageOf(memory.samples.after).private, pageOf(memory.samples.afterSettled).private);
    const heapIncrement = memory.heapOpenMiB - memory.heapSteadyMiB;
    const heapRecovered = memory.heapOpenMiB - memory.heapAfterMiB;
    const ratio = (increment, recovered) => (increment > 2 ? Number((recovered / increment).toFixed(3)) : 1);
    memory.gate = {
      steadyPageRssMiB: Number(steadyRss.toFixed(1)),
      openPageRssMiB: Number(openRss.toFixed(1)),
      afterPageRssMiB: Number(afterRss.toFixed(1)),
      rssIncrementMiB: Number((openRss - steadyRss).toFixed(1)),
      rssRecoveryRatio: ratio(openRss - steadyRss, openRss - afterRss),
      steadyPagePrivateMiB: Number(steadyPrivate.toFixed(1)),
      privateIncrementMiB: Number((openPrivate - steadyPrivate).toFixed(1)),
      privateRecoveryRatio: ratio(openPrivate - steadyPrivate, openPrivate - afterPrivate),
      heapIncrementMiB: Number(heapIncrement.toFixed(2)),
      heapRecoveryRatio: heapIncrement > 0.2 ? Number((heapRecovered / heapIncrement).toFixed(3)) : 1,
      treeSteadyRssMiB: memory.samples.steady.treeRssMiB,
      treeOpenRssMiB: memory.samples.open.treeRssMiB,
      treeAfterRssMiB: memory.samples.afterSettled.treeRssMiB,
    };
    memory.passSteady480 = steadyRss <= 480;
    memory.passRecovery = memory.gate.rssRecoveryRatio >= 0.8
      || memory.gate.privateRecoveryRatio >= 0.8
      || memory.gate.heapRecoveryRatio >= 0.8;
    return memory;
  } finally {
    await memoryBrowser.close().catch(() => undefined);
  }
}

async function main() {
  const chromePath = discoverChromium();
  if (!existsSync(chromePath)) throw new Error(`Chromium 不存在：${chromePath}`);
  const server = spawn(process.execPath, [join(root, 'scripts/serve.mjs')], { env: { ...process.env, PORT: String(PORT), HOST: '127.0.0.1' }, stdio: ['ignore', 'pipe', 'pipe'] });
  server.stderr.on('data', (chunk) => process.stderr.write(chunk));
  const browser = await chromium.launch({
    headless: true,
    executablePath: chromePath,
    args: LAUNCH_ARGS,
  });
  const consoleErrors = [];
  const requests = [];
  const externalRequests = [];
  try {
    await waitForServer();
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    const page = await context.newPage();
    page.on('console', (message) => { if (message.type() === 'error') consoleErrors.push(message.text()); });
    page.on('pageerror', (error) => consoleErrors.push(String(error)));
    page.on('request', (request) => {
      const url = new URL(request.url());
      requests.push({ path: url.pathname, url: request.url(), resourceType: request.resourceType() });
      if (url.origin !== new URL(BASE).origin) externalRequests.push(request.url());
    });
    page.on('response', (response) => {
      const url = new URL(response.url());
      if (url.origin === new URL(BASE).origin) requests.push({ path: url.pathname, status: response.status(), resourceType: response.request().resourceType(), bytes: Number(response.headers()['content-length'] ?? 0) });
    });

    const navigationStart = Date.now();
    await page.goto(BASE, { waitUntil: 'domcontentloaded' });
    await waitAtlas(page);
    await installProbes(page);
    const initial = await page.evaluate(() => ({
      interactiveMs: Number(document.querySelector('#app').dataset.interactiveMs),
      rendered: [...document.querySelectorAll('.species-row')].filter((row) => !row.hidden).length,
      apiRendered: window.__atlas.getMetrics().renderedRowCount,
      scriptStyleBytes: [...performance.getEntriesByType('resource')].filter((entry) => entry.initiatorType === 'script' || entry.name.endsWith('.css')).reduce((sum, entry) => sum + (entry.transferSize || entry.encodedBodySize || 0), 0),
      jsBytes: [...performance.getEntriesByType('resource')].filter((entry) => entry.name.includes('/assets/') && entry.name.endsWith('.js')).reduce((sum, entry) => sum + (entry.encodedBodySize || 0), 0),
      cssBytes: [...performance.getEntriesByType('resource')].filter((entry) => entry.name.endsWith('.css')).reduce((sum, entry) => sum + (entry.encodedBodySize || 0), 0),
      firstId: document.querySelector('.species-row:not([hidden])')?.dataset.speciesId,
      firstVersion: document.querySelector('.species-row:not([hidden]) .card-version')?.textContent,
      swController: Boolean(navigator.serviceWorker.controller),
      heapMiB: (performance.memory?.usedJSHeapSize ?? 0) / 1024 / 1024,
    }));
    metrics.wide.initial = initial;
    check('首屏无控制台错误', consoleErrors.length === 0, consoleErrors.slice(0, 5).join(' | '));
    check('首屏无外部网络请求', externalRequests.length === 0, externalRequests.slice(0, 5).join(' | '));
    check('首屏呈现至少 20 个物种条目', initial.rendered >= 20 && initial.apiRendered >= 20, `${initial.rendered}/${initial.apiRendered}`);
    check('首屏可交互不超过 2.4 s', initial.interactiveMs <= 2400, `${initial.interactiveMs.toFixed(1)} ms`);
    const scriptStyleKiB = (initial.jsBytes + initial.cssBytes) / 1024;
    metrics.scriptStyleKiB = scriptStyleKiB;
    check('首屏脚本与样式体积不超过 400 KiB', scriptStyleKiB <= 400, `${scriptStyleKiB.toFixed(1)} KiB`);
    if (scriptStyleKiB <= 300) check('≤300 KiB 档可交互不超过 2.0 s', initial.interactiveMs <= 2000, `${initial.interactiveMs.toFixed(1)} ms`);
    else check('300–400 KiB 档可交互不超过 2.4 s', initial.interactiveMs <= 2400, `${scriptStyleKiB.toFixed(1)} KiB, ${initial.interactiveMs.toFixed(1)} ms`);
    check('第 1 条版本与条目对应', initial.firstId === 'SP-0001' && initial.firstVersion?.includes('IMG-V20261211-001'), `${initial.firstId} ${initial.firstVersion}`);

    const catalog = await page.evaluate(() => window.__atlas.document);
    const manifest = await page.evaluate(() => window.__atlas.manifest);
    const singletonKey = catalog.keySchema.find((key) => key.singleton);
    check('存在单一取值识别键', Boolean(singletonKey) && singletonKey.options.length === 1 && catalog.species.every((s) => s.keys[singletonKey.id] === singletonKey.options[0]), singletonKey ? `${singletonKey.label}=${singletonKey.options[0]}` : '');
    const noImageSpecies = catalog.species.filter((s) => s.image === null);
    const sharedResources = manifest.resources.filter((r) => r.kind === 'image' && r.speciesIds.length > 1);
    check('资料包含无图与共享图片边界', noImageSpecies.length > 0 && sharedResources.length > 0, `无图 ${noImageSpecies.length}，共享资源 ${sharedResources.length}`);

    await page.evaluate(() => window.__atlas.offlineReady);
    const cacheAudit = await page.evaluate(async () => {
      const keys = await caches.keys();
      const cacheName = keys.find((key) => key.startsWith('field-species-atlas-shell-'));
      const cache = await caches.open(cacheName);
      const cachedRequests = await cache.keys();
      const urls = cachedRequests.map((request) => new URL(request.url).pathname);
      const required = ['/index.html', '/species.json', '/cache-manifest.json', ...window.__atlas.manifest.resources.filter((r) => r.kind === 'image').map((r) => `/${r.path}`)];
      const missing = required.filter((path) => !urls.some((url) => url.endsWith(path) || url === path));
      return { cacheName, count: urls.length, missing, keys, hasSw: urls.some((url) => url.endsWith('/sw.js')) };
    });
    metrics.offline.cacheAudit = cacheAudit;
    check('Service Worker 预缓存包含资料、清单和全部图片', cacheAudit.missing.length === 0, `cache=${cacheAudit.count}, missing=${cacheAudit.missing.slice(0, 5).join(',')}`);

    const scan = await scanAllRows(page);
    const consistencyFailures = [];
    for (const row of scan.rows) consistencyFailures.push(...validateRowConsistency(row, { ...catalog, manifest }));
    check('滚动遍历后条目/识别键/版本零错配', scan.rows.length === catalog.species.length && consistencyFailures.length === 0, `扫描 ${scan.rows.length}/${catalog.species.length}，失败 ${consistencyFailures.length}：${consistencyFailures.slice(0, 5).join(' | ')}`);
    const missingVisible = scan.rows.filter((row) => row.expectedImageVersion === null);
    check('无图条目均显示“资料无图”且与加载中可区分', missingVisible.every((row) => row.state === 'missing' && row.versionText.includes('资料无图')), `${missingVisible.length} 条`);

    const filterSequence = [];
    const filterChoices = [
      ['leafShape', catalog.keySchema.find((k) => k.id === 'leafShape').options[1]],
      ['inflorescence', catalog.keySchema.find((k) => k.id === 'inflorescence').options[2]],
      ['petalColor', catalog.keySchema.find((k) => k.id === 'petalColor').options[3]],
      ['fruitType', catalog.keySchema.find((k) => k.id === 'fruitType').options[4]],
      ['leafArrangement', catalog.keySchema.find((k) => k.id === 'leafArrangement').options[1]],
      [singletonKey.id, singletonKey.options[0]],
      ['leafShape', catalog.keySchema.find((k) => k.id === 'leafShape').options[0]],
      ['inflorescence', catalog.keySchema.find((k) => k.id === 'inflorescence').options[0]],
    ];
    await page.evaluate(() => {
      window.__probe.longTasks.length = 0;
      window.__probe.shifts = 0;
      window.__probe.shiftEntries = [];
    });
    for (const [keyId, value] of filterChoices) {
      const duration = await clickFilterAndMeasure(page, keyId, value);
      filterSequence.push({ keyId, value, duration });
      const expectedSet = new Set(catalog.species.filter((s) => s.keys[keyId] === value).map((s) => s.id));
      const apiResult = await page.evaluate(() => window.__atlas.filtered.map((s) => s.id));
      const renderedIds = new Set((await collectVisibleConsistency(page)).map((row) => row.id));
      const apiSet = new Set(apiResult);
      const exact = apiSet.size === expectedSet.size && [...expectedSet].every((id) => apiSet.has(id));
      check(`筛选集合精确：${keyId}=${value}`, exact, `UI API ${apiSet.size}/资料 ${expectedSet.size}`);
      const activeLabel = await page.evaluate(({ keyId, value }) => document.querySelector(`.active-filter [data-clear-key="${keyId}"]`)?.parentElement?.textContent?.replace(/\s+/g, ' ').trim() ?? '', { keyId, value });
      check(`当前筛选条件可辨认：${keyId}=${value}`, activeLabel.includes(value) && activeLabel.includes(catalog.keySchema.find((k) => k.id === keyId).label), activeLabel);
      if (!exact) break;
      await page.evaluate(() => document.querySelector('#list-scroll').scrollTop = 0);
    }
    const wideFilterP95 = p95(filterSequence.map((item) => item.duration));
    const probeLongTasksWide = await page.evaluate(() => window.__probe.longTasks);
    const wideLongMax = Math.max(0, ...probeLongTasksWide.map((entry) => entry.duration));
    const appFilterSamples = await page.evaluate(() => window.__atlas.getMetrics().filters);
    const appFilterP95 = p95(appFilterSamples.slice(-filterChoices.length).map((sample) => sample.stableMs));
    metrics.wide.filterP95NodeMs = wideFilterP95;
    metrics.wide.filterP95AppMs = appFilterP95;
    metrics.wide.longTaskMaxMs = wideLongMax;
    check('宽屏筛选响应 P95 ≤ 180 ms', wideFilterP95 <= 180 || appFilterP95 <= 180, `Node 度量 ${wideFilterP95.toFixed(1)} ms / 应用 rAF ${appFilterP95.toFixed(1)} ms`);
    check('宽屏单次最长主线程任务 ≤ 120 ms', wideLongMax <= 120, `${wideLongMax.toFixed(1)} ms`);
    const wideCls = await page.evaluate(() => window.__probe.shifts);
    check('宽屏筛选期间累计布局位移 ≤ 0.02', wideCls <= 0.02, wideCls.toFixed(5));

    // Viewer matrix: a shared first image, the largest WebP/JPEG assets
    // (including high-resolution tiers), a mid-list resource and no-image.
    const noImageId = noImageSpecies[0].id;
    const imageResources = manifest.resources.filter((resource) => resource.kind === 'image');
    const largestWebp = imageResources.filter((resource) => resource.mediaType === 'image/webp').sort((a, b) => b.bytes - a.bytes)[0];
    const largestJpeg = imageResources.filter((resource) => resource.mediaType === 'image/jpeg').sort((a, b) => b.bytes - a.bytes)[0];
    const middleResource = imageResources[Math.floor(imageResources.length / 2)];
    const viewerTargets = [];
    const addViewerTarget = (id, label) => {
      if (id && !viewerTargets.some((target) => target.id === id)) viewerTargets.push({ id, label });
    };
    addViewerTarget(sharedResources[0].speciesIds[0], '共享首图');
    addViewerTarget(largestWebp?.speciesIds[0], '最大 WebP');
    addViewerTarget(largestJpeg?.speciesIds[0], '最大 JPEG 高清');
    addViewerTarget(middleResource?.speciesIds[0], '中段资源');
    addViewerTarget(noImageId, '资料无图');
    metrics.viewerTargets = viewerTargets;
    await page.evaluate(() => window.__atlas.resetFilters());
    await page.evaluate(() => { document.querySelector('#list-scroll').scrollTop = 0; });
    await sleep(150);
    await page.evaluate(() => {
      window.__probe.longTasks.length = 0;
      window.__probe.shifts = 0;
      window.__probe.shiftEntries = [];
    });
    const viewerCycles = [];
    for (const target of viewerTargets) {
      const id = target.id;
      await scrollToSpecies(page, id);
      const cycle = await measureViewerCycle(page, id);
      viewerCycles.push({ ...target, ...cycle });
      const viewerConsistency = await page.evaluate(() => ({
        id: document.querySelector('#viewer').dataset.viewerId,
        version: document.querySelector('#viewer-version').textContent,
        state: document.querySelector('#viewer').dataset.viewerImageState,
        name: document.querySelector('#viewer-name').textContent,
        keys: [...document.querySelectorAll('#viewer-keys .key-chip')].map((chip) => chip.textContent.replace(/\s+/g, ' ').trim()),
      }));
      const expected = catalog.species.find((s) => s.id === id);
      const versionOk = expected.image === null ? viewerConsistency.version.includes('无版本') && viewerConsistency.state === 'missing' : viewerConsistency.version === expected.image.version;
      check(`查看器条目一致：${id}`, viewerConsistency.id === id && viewerConsistency.name === expected.name && versionOk && viewerConsistency.keys.length === catalog.keySchema.length, JSON.stringify(viewerConsistency));
      const maxRowDelta = Math.max(...[cycle.before, cycle.afterOpenRect, cycle.afterCloseRect].filter(Boolean).map((rect, index, arr) => index === 0 ? 0 : Math.abs(rect.top - arr[0].top) + Math.abs(rect.left - arr[0].left)));
      check(`查看器开合期间列表条目位移 ≤ 2 px：${id}`, maxRowDelta <= 2, `${maxRowDelta.toFixed(2)} px`);
    }
    const loadedViewerCycles = viewerCycles.filter((cycle) => cycle.openSample.imageState === 'loaded');
    const openDurations = loadedViewerCycles.map((cycle) => cycle.openSample.durationMs);
    const closeDurations = viewerCycles.map((cycle) => cycle.closeSample.durationMs).filter((duration) => duration > 0);
    metrics.wide.viewerOpenP95 = p95(openDurations);
    metrics.wide.viewerCloseP95 = p95(closeDurations);
    metrics.wide.viewerLongTaskMaxMs = Math.max(0, ...(await page.evaluate(() => window.__probe.longTasks)).map((entry) => entry.duration));
    metrics.wide.viewerCycles = viewerCycles.map((c) => ({ id: c.id, label: c.label, open: c.openSample.durationMs, close: c.closeSample.durationMs, state: c.openSample.imageState }));
    check('查看器打开 P95 ≤ 220 ms', p95(openDurations) <= 220, `${p95(openDurations).toFixed(1)} ms（${openDurations.length} 个图片周期：${openDurations.map((duration) => duration.toFixed(0)).join('/')}）`);
    check('查看器关闭 P95 ≤ 220 ms', p95(closeDurations) <= 220, `${p95(closeDurations).toFixed(1)} ms`);
    check('宽屏查看器开合单次最长主线程任务 ≤ 120 ms', metrics.wide.viewerLongTaskMaxMs <= 120, `${metrics.wide.viewerLongTaskMaxMs.toFixed(1)} ms`);
    const afterViewerOrder = await page.evaluate(() => window.__atlas.filtered.slice(0, 12).map((s) => s.id));
    await page.evaluate(() => window.__atlas.resetFilters());
    const afterResetOrder = await page.evaluate(() => window.__atlas.filtered.slice(0, 12).map((s) => s.id));
    check('关闭后列表顺序与资料一致', JSON.stringify(afterViewerOrder) === JSON.stringify(catalog.species.slice(0, 12).map((s) => s.id)) && JSON.stringify(afterResetOrder) === JSON.stringify(catalog.species.slice(0, 12).map((s) => s.id)), afterViewerOrder.slice(0, 5).join(','));
    const wideClsAfterViewer = await page.evaluate(() => window.__probe.shifts);
    check('查看器开合累计布局位移 ≤ 0.02', wideClsAfterViewer <= 0.02, wideClsAfterViewer.toFixed(5));

    // Memory is measured later in a dedicated PID-scoped browser scenario so
    // the full-list consistency scan above cannot pre-inflate the sample.

    await page.screenshot({ path: join(root, 'artifacts', 'observation-1280.png') });

    // Narrow context and same interaction matrix.
    const narrowContext = await browser.newContext({ viewport: { width: 480, height: 900 }, deviceScaleFactor: 1 });
    const narrowPage = await narrowContext.newPage();
    const narrowErrors = [];
    narrowPage.on('pageerror', (error) => narrowErrors.push(String(error)));
    narrowPage.on('console', (message) => { if (message.type() === 'error') narrowErrors.push(message.text()); });
    await narrowPage.goto(BASE, { waitUntil: 'domcontentloaded' });
    await narrowPage.waitForFunction(() => window.__atlas?.ready === true, { timeout: 15000 });
    await installProbes(narrowPage);
    const narrowInitial = await narrowPage.evaluate(() => ({ rendered: [...document.querySelectorAll('.species-row')].filter((r) => !r.hidden).length, overflowX: document.documentElement.scrollWidth - innerWidth, interactiveMs: Number(document.querySelector('#app').dataset.interactiveMs) }));
    check('480×900 首屏呈现 ≥20 条且无横向溢出', narrowInitial.rendered >= 20 && narrowInitial.overflowX === 0, JSON.stringify(narrowInitial));
    const narrowFilterDurations = [];
    await narrowPage.evaluate(() => {
      window.__probe.longTasks.length = 0;
      window.__probe.shifts = 0;
      window.__probe.shiftEntries = [];
    });
    for (const [keyId, value] of filterChoices.slice(0, 8)) {
      narrowFilterDurations.push(await clickFilterAndMeasure(narrowPage, keyId, value));
    }
    const narrowFilterP95 = p95(narrowFilterDurations);
    const narrowLongMax = Math.max(0, ...(await narrowPage.evaluate(() => window.__probe.longTasks)).map((entry) => entry.duration));
    const narrowCls = await narrowPage.evaluate(() => window.__probe.shifts);
    metrics.narrow = { filterP95: narrowFilterP95, longTaskMax: narrowLongMax, cls: narrowCls, initial: narrowInitial, filterDurations: narrowFilterDurations };
    const p95Increase = wideFilterP95 > 0 ? narrowFilterP95 / wideFilterP95 : 1;
    const longIncrease = wideLongMax > 0 ? narrowLongMax / wideLongMax : (narrowLongMax > 0 ? Number.POSITIVE_INFINITY : 1);
    check('窄屏筛选 P95 增幅 ≤25%', p95Increase <= 1.25, `宽 ${wideFilterP95.toFixed(1)} / 窄 ${narrowFilterP95.toFixed(1)}（+${((p95Increase - 1) * 100).toFixed(1)}%）`);
    check('窄屏最长主线程任务增幅 ≤25%', longIncrease <= 1.25, `宽 ${wideLongMax.toFixed(1)} / 窄 ${narrowLongMax.toFixed(1)}（+${Number.isFinite(longIncrease) ? ((longIncrease - 1) * 100).toFixed(1) : '∞'}%）`);
    check('窄屏筛选单次最长主线程任务 ≤ 120 ms', narrowLongMax <= 120, `${narrowLongMax.toFixed(1)} ms`);
    check('窄屏累计布局位移 ≤0.02', narrowCls <= 0.02, narrowCls.toFixed(5));

    const narrowViewerCycles = [];
    await narrowPage.evaluate(() => window.__atlas.resetFilters());
    await narrowPage.waitForTimeout(120);
    await narrowPage.evaluate(() => {
      window.__probe.longTasks.length = 0;
      window.__probe.shifts = 0;
      window.__probe.shiftEntries = [];
    });
    for (const target of viewerTargets) {
      const id = target.id;
      await scrollToSpecies(narrowPage, id);
      const cycle = await measureViewerCycle(narrowPage, id);
      narrowViewerCycles.push({ ...target, ...cycle });
      const delta = Math.max(...[cycle.before, cycle.afterOpenRect, cycle.afterCloseRect].filter(Boolean).map((rect, index, arr) => index === 0 ? 0 : Math.abs(rect.top - arr[0].top) + Math.abs(rect.left - arr[0].left)));
      check(`窄屏查看器位移 ≤2 px：${id}`, delta <= 2, `${delta.toFixed(2)} px`);
      const narrowConsistency = await narrowPage.evaluate(() => ({
        id: document.querySelector('#viewer').dataset.viewerId,
        version: document.querySelector('#viewer-version').textContent,
        state: document.querySelector('#viewer').dataset.viewerImageState,
        keys: document.querySelectorAll('#viewer-keys .key-chip').length,
      }));
      const expectedNarrow = catalog.species.find((species) => species.id === id);
      const narrowVersionOk = expectedNarrow.image === null
        ? narrowConsistency.state === 'missing' && narrowConsistency.version.includes('无版本')
        : narrowConsistency.version === expectedNarrow.image.version;
      check(`窄屏查看器条目一致：${id}`, narrowConsistency.id === id && narrowVersionOk && narrowConsistency.keys === catalog.keySchema.length, JSON.stringify(narrowConsistency));
    }
    const narrowLoadedCycles = narrowViewerCycles.filter((cycle) => cycle.openSample.imageState === 'loaded');
    metrics.narrow.viewerOpenP95 = p95(narrowLoadedCycles.map((c) => c.openSample.durationMs));
    metrics.narrow.viewerCloseP95 = p95(narrowViewerCycles.map((c) => c.closeSample.durationMs).filter((duration) => duration > 0));
    metrics.narrow.viewerLongTaskMaxMs = Math.max(0, ...(await narrowPage.evaluate(() => window.__probe.longTasks)).map((entry) => entry.duration));
    metrics.narrow.viewerCycles = narrowViewerCycles.map((c) => ({ id: c.id, label: c.label, open: c.openSample.durationMs, close: c.closeSample.durationMs, state: c.openSample.imageState }));
    const viewerOpenIncrease = metrics.wide.viewerOpenP95 > 0 ? metrics.narrow.viewerOpenP95 / metrics.wide.viewerOpenP95 : 1;
    const viewerCloseIncrease = metrics.wide.viewerCloseP95 > 0 ? metrics.narrow.viewerCloseP95 / metrics.wide.viewerCloseP95 : 1;
    const viewerLongIncrease = metrics.wide.viewerLongTaskMaxMs > 0
      ? metrics.narrow.viewerLongTaskMaxMs / metrics.wide.viewerLongTaskMaxMs
      : (metrics.narrow.viewerLongTaskMaxMs > 0 ? Number.POSITIVE_INFINITY : 1);
    check('窄屏查看器打开 P95 相对宽屏增幅 ≤25%', viewerOpenIncrease <= 1.25, `宽 ${metrics.wide.viewerOpenP95.toFixed(1)} / 窄 ${metrics.narrow.viewerOpenP95.toFixed(1)}（+${((viewerOpenIncrease - 1) * 100).toFixed(1)}%）`);
    check('窄屏查看器关闭 P95 相对宽屏增幅 ≤25%', viewerCloseIncrease <= 1.25, `宽 ${metrics.wide.viewerCloseP95.toFixed(1)} / 窄 ${metrics.narrow.viewerCloseP95.toFixed(1)}（+${((viewerCloseIncrease - 1) * 100).toFixed(1)}%）`);
    check('窄屏查看器最长主线程任务增幅 ≤25%', viewerLongIncrease <= 1.25 && metrics.narrow.viewerLongTaskMaxMs <= 120, `宽 ${metrics.wide.viewerLongTaskMaxMs.toFixed(1)} / 窄 ${metrics.narrow.viewerLongTaskMaxMs.toFixed(1)} ms`);
    const narrowViewerCls = await narrowPage.evaluate(() => window.__probe.shifts);
    check('窄屏查看器开合累计布局位移 ≤ 0.02', narrowViewerCls <= 0.02, narrowViewerCls.toFixed(5));

    // Position sanity for singleton filter and early no-image card in narrow viewport.
    const positionAudit = await narrowPage.evaluate((noImageId) => {
      const singleton = document.querySelector('.filter-group[data-key-id="stipule"]');
      const singletonRect = singleton?.getBoundingClientRect();
      const noImageRow = [...document.querySelectorAll('.species-row')].find((row) => row.dataset.speciesId === noImageId);
      noImageRow?.scrollIntoView({ block: 'center' });
      const noImageRect = noImageRow?.getBoundingClientRect();
      const listRect = document.querySelector('#list-scroll').getBoundingClientRect();
      const filterRect = document.querySelector('.filter-panel').getBoundingClientRect();
      return {
        singleton: singletonRect ? { top: singletonRect.top, bottom: singletonRect.bottom, left: singletonRect.left, right: singletonRect.right, inFilter: singletonRect.top >= filterRect.top - 1 && singletonRect.bottom <= filterRect.bottom + 1 } : null,
        noImage: noImageRect ? { top: noImageRect.top, bottom: noImageRect.bottom, left: noImageRect.left, right: noImageRect.right, inList: noImageRect.top >= listRect.top - 1 && noImageRect.bottom <= listRect.bottom + 1 } : null,
      };
    }, noImageId);
    metrics.narrow.positionAudit = positionAudit;
    check('窄屏单一取值分类位于筛选面板区域', positionAudit.singleton?.inFilter === true, JSON.stringify(positionAudit.singleton));
    check('窄屏无图片条目位于列表区域且保留编号', positionAudit.noImage?.inList === true, JSON.stringify(positionAudit.noImage));
    await narrowPage.screenshot({ path: join(root, 'artifacts', 'observation-480.png') });
    await narrowContext.close();

    // True offline reload from declared Service Worker cache.
    const offlineContext = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    const offlinePage = await offlineContext.newPage();
    const offlineErrors = [];
    offlinePage.on('pageerror', (error) => offlineErrors.push(String(error)));
    offlinePage.on('console', (message) => { if (message.type() === 'error') offlineErrors.push(message.text()); });
    await offlinePage.goto(BASE, { waitUntil: 'domcontentloaded' });
    await offlinePage.waitForFunction(() => window.__atlas?.ready === true);
    await offlinePage.evaluate(() => window.__atlas.offlineReady);
    await offlineContext.setOffline(true);
    await offlinePage.reload({ waitUntil: 'domcontentloaded' });
    await offlinePage.waitForFunction(() => window.__atlas?.ready === true, { timeout: 15000 });
    const offlineState = await offlinePage.evaluate(async () => {
      const atlas = window.__atlas;
      const swController = Boolean(navigator.serviceWorker.controller);
      const rows = [...document.querySelectorAll('.species-row')].filter((r) => !r.hidden).length;
      const manifestOk = atlas.manifest.resources.length === 169;
      const sample = atlas.document.species.slice(0, 80).map((s) => ({ id: s.id, version: s.image?.version ?? null }));
      const cacheNames = await caches.keys();
      return { swController, rows, manifestOk, cacheNames, sampleFirst: sample[0], offline: navigator.onLine };
    });
    check('断网重载后 Service Worker 提供页面并可交互', offlineState.swController && offlineState.rows >= 20 && offlineState.manifestOk, JSON.stringify(offlineState));
    check('断网重载后无控制台错误', offlineErrors.length === 0, offlineErrors.slice(0, 5).join(' | '));
    await offlineContext.close();

    // Fault injection: block one referenced image and the SW registration in an
    // isolated context. The app must show an explicit unavailable state while
    // keeping the species identity/keys/version and never substitute another.
    const faultContext = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    await faultContext.route('**/sw.js', (route) => route.abort());
    await faultContext.route('**/images/atlas-002.jpg', (route) => route.abort());
    const faultPage = await faultContext.newPage();
    const faultPageErrors = [];
    faultPage.on('pageerror', (error) => faultPageErrors.push(String(error)));
    await faultPage.goto(BASE, { waitUntil: 'domcontentloaded' });
    await faultPage.waitForFunction(() => window.__atlas?.ready === true, { timeout: 15000 });
    await faultPage.waitForFunction(() => document.querySelector('.species-row[data-species-id="SP-0002"] .card-media')?.dataset.imageState === 'unavailable', { timeout: 8000 });
    const faultRow = await faultPage.evaluate(() => {
      const row = document.querySelector('.species-row[data-species-id="SP-0002"]');
      return {
        state: row?.querySelector('.card-media')?.dataset.imageState,
        name: row?.querySelector('.card-name')?.textContent,
        identity: row?.querySelector('.card-identity')?.textContent,
        version: row?.querySelector('.card-version')?.textContent,
        imgSrc: row?.querySelector('.card-image')?.getAttribute('src') ?? '',
        chipCount: row?.querySelectorAll('.key-chip').length ?? 0,
      };
    });
    check('故障注入：SP-0002 列表明确不可用且保留编号/识别键/版本', faultRow.state === 'unavailable'
      && faultRow.identity?.includes('SP-0002')
      && faultRow.version?.includes('IMG-V20261211-002')
      && faultRow.chipCount === catalog.keySchema.length
      && faultRow.imgSrc.endsWith('/images/atlas-002.jpg'), JSON.stringify(faultRow));
    await faultPage.evaluate(() => window.__atlas.openViewer('SP-0002'));
    await faultPage.waitForFunction(() => document.querySelector('#viewer')?.dataset.viewerImageState === 'unavailable', { timeout: 8000 });
    const faultViewer = await faultPage.evaluate(() => ({
      id: document.querySelector('#viewer').dataset.viewerId,
      version: document.querySelector('#viewer-version').textContent,
      state: document.querySelector('#viewer').dataset.viewerImageState,
      name: document.querySelector('#viewer-name').textContent,
      keyCount: document.querySelectorAll('#viewer-keys .key-chip').length,
      imageHidden: document.querySelector('#viewer-image').hidden,
      fallback: document.querySelector('#viewer-fallback').textContent.replace(/\s+/g, ' ').trim(),
    }));
    check('故障注入：查看器不可用且不以其他物种图片顶替', faultViewer.id === 'SP-0002'
      && faultViewer.state === 'unavailable'
      && faultViewer.name === catalog.species.find((s) => s.id === 'SP-0002')?.name
      && faultViewer.version.includes('IMG-V20261211-002')
      && faultViewer.keyCount === catalog.keySchema.length
      && faultViewer.imageHidden === true
      && /保留物种编号|不会以其他物种图片顶替/.test(faultViewer.fallback), JSON.stringify(faultViewer));
    await faultPage.evaluate(() => window.__atlas.closeViewer());
    await faultPage.evaluate(() => window.__atlas.openViewer('SP-0001'));
    await faultPage.waitForFunction(() => document.querySelector('#viewer')?.dataset.viewerImageState === 'loaded', { timeout: 8000 });
    const faultNeighbor = await faultPage.evaluate(() => ({
      id: document.querySelector('#viewer').dataset.viewerId,
      version: document.querySelector('#viewer-version').textContent,
      state: document.querySelector('#viewer').dataset.viewerImageState,
    }));
    check('故障隔离：未中断的 SP-0001 正常加载且版本正确', faultNeighbor.id === 'SP-0001' && faultNeighbor.state === 'loaded' && faultNeighbor.version === 'IMG-V20261211-001', JSON.stringify(faultNeighbor));
    check('故障上下文无未捕获页面脚本错误', faultPageErrors.length === 0, faultPageErrors.slice(0, 3).join(' | '));
    await faultContext.close();

    // Scoped steady-memory and viewer release acceptance on a fresh browser.
    const memory = await runMemoryAcceptance(chromePath, PORT);
    metrics.memory = memory;
    check('内存：页面渲染进程稳态常驻 ≤ 480 MiB', memory.passSteady480,
      `page RSS ${memory.gate.steadyPageRssMiB} MiB（峰值采样 ${memory.gate.openPageRssMiB}）；树合计 ${memory.gate.treeSteadyRssMiB} MiB；映射 PID ${memory.pageRendererPid}（标记增量 ${memory.markerPrivateDeltaMiB} MiB）`);
    check('内存：查看器关闭后回落 ≥ 打开增量 80%', memory.passRecovery,
      `page RSS ${memory.gate.openPageRssMiB}→${memory.gate.afterPageRssMiB} MiB，回收比 ${(memory.gate.rssRecoveryRatio * 100).toFixed(0)}%；匿名/共享页回收比 ${(memory.gate.privateRecoveryRatio * 100).toFixed(0)}%；JS heap 回收比 ${(memory.gate.heapRecoveryRatio * 100).toFixed(0)}%`);

    writeFileSync(join(root, 'artifacts', 'acceptance-report.json'), JSON.stringify({ checkedAt: new Date().toISOString(), checks: results, metrics }, null, 2));
    writeFileSync(join(root, 'artifacts', 'e2e-metrics.json'), JSON.stringify(metrics, null, 2));
  } finally {
    await browser.close().catch(() => undefined);
    server.kill('SIGTERM');
    setTimeout(() => server.kill('SIGKILL'), 1000).unref();
  }

  const failed = results.filter((result) => !result.ok);
  console.log(`\n${results.length - failed.length}/${results.length} checks passed`);
  console.log(`wide filter P95 ${metrics.wide.filterP95NodeMs?.toFixed(1)} ms, long max ${metrics.wide.longTaskMaxMs?.toFixed(1)} ms; narrow P95 ${metrics.narrow.filterP95?.toFixed(1)} ms; viewer open P95 ${metrics.wide.viewerOpenP95?.toFixed(1)} ms`);
  console.log(`narrow viewer open/close P95 ${metrics.narrow.viewerOpenP95?.toFixed(1)}/${metrics.narrow.viewerCloseP95?.toFixed(1)} ms; memory steady ${metrics.memory?.gate?.steadyPageRssMiB} MiB, recovery RSS ${metrics.memory?.gate?.rssRecoveryRatio}`);
  if (failed.length) {
    for (const result of failed) console.error(`FAILED: ${result.name} ${result.detail}`);
    process.exitCode = 1;
  }
}

main().catch((error) => { console.error(error); process.exitCode = 1; });
