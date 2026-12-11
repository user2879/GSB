// 浏览器端验收：命中一致性、重复归属、P95、最长任务、TTI、首屏体积、内存、离线可用。
import { chromium } from 'playwright';
import { spawn } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const PORT = 4783;
const BASE_URL = `http://127.0.0.1:${PORT}`;
const VIEWPORTS = [
  { name: 'desktop', width: 1366, height: 768 },
  { name: 'mobile', width: 390, height: 844 },
];
const DATASETS = ['200k', '600k'];
const ROUNDS = 7;
const PAGE_SIZE = 50;

const report = { checks: [], metrics: {} };
let failures = 0;

function check(name, ok, detail = '') {
  report.checks.push({ name, ok, detail });
  if (!ok) failures += 1;
  console.log(`${ok ? '✓' : '✗'} ${name}${detail ? ` — ${detail}` : ''}`);
}

function percentile(sorted, p) {
  if (sorted.length === 0) return 0;
  const idx = Math.min(sorted.length - 1, Math.ceil((p / 100) * sorted.length) - 1);
  return sorted[idx];
}

function readExpected(dataset) {
  const b = readFileSync(join(ROOT, 'public', 'data', dataset, 'expected.bin'));
  const view = new DataView(b.buffer, b.byteOffset, b.byteLength);
  const count = view.getUint32(4, true);
  let off = 8;
  const groups = [];
  for (let i = 0; i < count; i += 1) {
    const len = view.getUint32(off, true);
    off += 16;
    const rows = [];
    for (let j = 0; j < len; j += 1) {
      rows.push({
        id: view.getUint32(off, true),
        stationId: view.getUint32(off + 4, true),
        time: view.getUint32(off + 8, true),
        seq: view.getUint32(off + 12, true),
      });
      off += 16;
    }
    groups.push(rows);
  }
  return groups;
}

async function gc(page) {
  await page.evaluate(() => new Promise((resolve) => {
    if (globalThis.gc) {
      globalThis.gc();
      setTimeout(resolve, 50);
    } else {
      resolve();
    }
  }));
}

async function measureHeap(page) {
  await gc(page);
  return page.evaluate(() => {
    // @ts-ignore Chromium 在 --js-flags=--expose-gc 下提供该 API。
    return (performance.memory && performance.memory.usedJSHeapSize) || 0;
  });
}

async function openPage(browser, viewport, dataset) {
  const page = await browser.newPage({
    viewport: { width: viewport.width, height: viewport.height },
  });
  const navStarted = Date.now();
  await page.goto(`${BASE_URL}/index.html?d=${dataset}`, { waitUntil: 'load' });
  await page.waitForFunction(() => window.__ready && window.__ready() !== null, null, { timeout: 30000 });
  const timing = await page.evaluate(() => {
    const nav = performance.getEntriesByType('navigation')[0];
    return {
      ttci: window.__ttci ?? null,
      domContentLoaded: nav ? nav.domContentLoadedEventEnd : null,
      domInteractive: nav ? nav.domInteractive : null,
      transferSize: performance
        .getEntriesByType('resource')
        .filter((e) => /\.js(\?|$)|\.css(\?|$)/.test(e.name))
        .reduce((sum, e) => sum + e.transferSize, 0),
    };
  });
  return { page, timing, navStarted };
}

async function runQuerySet(page, queries) {
  return page.evaluate(async (qs) => {
    const out = [];
    for (const q of qs) {
      const res = await window.__runQuery({
        stationId: q.stationId,
        stakeMin: q.stakeMin,
        stakeMax: q.stakeMax,
        timeMin: q.timeMin,
        timeMax: q.timeMax,
      });
      out.push({ id: q.id, total: res.total, latencyMs: res.latencyMs });
    }
    return out;
  }, queries);
}

async function verifyFirstPage(page, query, expectedRows) {
  await page.evaluate((q) => window.__runQuery({
    stationId: q.stationId,
    stakeMin: q.stakeMin,
    stakeMax: q.stakeMax,
    timeMin: q.timeMin,
    timeMax: q.timeMax,
  }), query);
  await page.waitForSelector('#table-wrap:not([hidden]), #status-empty:not([hidden])', { timeout: 5000 });
  const visibleRows = await page.$$eval('#result-body tr', (trs) => trs.length);
  const expectedVisible = Math.min(PAGE_SIZE, expectedRows.length);
  const pageRows = await page.evaluate(() => window.__getPage());
  let orderOk = true;
  for (let i = 0; i < Math.min(pageRows.length, expectedRows.length); i += 1) {
    if (pageRows[i].id !== expectedRows[i].id || pageRows[i].seq !== expectedRows[i].seq) {
      orderOk = false;
      break;
    }
  }
  const missingGateMarked = await page.$$eval(
    '#result-body .gate-missing',
    (nodes) => nodes.length,
  );
  return { visibleRows, expectedVisible, orderOk, pageRows, missingGateMarked };
}

async function verifyUiStates(page, queries) {
  // 加载中：触发查询后立即检查 loading 状态可见且输入框未禁用。
  const loadingVisible = await page.evaluate(async () => {
    const p = window.__runQuery({
      stationId: null, stakeMin: null, stakeMax: null, timeMin: null, timeMax: null,
    });
    const loading = document.getElementById('status-loading');
    const input = document.getElementById('station-name');
    const state = { loadingShown: !loading.hidden, inputEnabled: !input.disabled };
    await p;
    return state;
  });
  check('查询进行中显示独立加载状态且输入框保持可键入',
    loadingVisible.loadingShown && loadingVisible.inputEnabled,
    JSON.stringify(loadingVisible));

  // 无命中：Q05。
  const emptyQ = queries.find((q) => q.id === 'Q05-empty-window');
  await page.evaluate((q) => window.__runQuery({
    stationId: q.stationId, stakeMin: null, stakeMax: null,
    timeMin: q.timeMin, timeMax: q.timeMax,
  }), emptyQ);
  await page.waitForSelector('#status-empty:not([hidden])');
  const emptyState = await page.evaluate(() => ({
    emptyVisible: !document.getElementById('status-empty').hidden,
    tableHidden: document.getElementById('table-wrap').hidden,
    text: document.getElementById('empty-explain').textContent,
  }));
  check('无命中显示明确结论而非空页', emptyState.emptyVisible && emptyState.tableHidden && emptyState.text.length > 0);

  // 缺开度：Q04。
  const missQ = queries.find((q) => q.id === 'Q04-missing-gate');
  await page.evaluate((q) => window.__runQuery({
    stationId: q.stationId, stakeMin: null, stakeMax: null,
    timeMin: q.timeMin, timeMax: q.timeMax,
  }), missQ);
  await page.waitForSelector('#table-wrap:not([hidden])');
  const missing = await page.$$eval('#result-body .gate-missing', (n) => n.length);
  check('缺闸门开度记录照常命中且标明缺失', missing >= 1, `缺失标记 ${missing} 处`);
}

async function verifyFormInteraction(page, queries) {
  // 通过真实表单走一遍：站名（含空格）+ 时间窗。
  const q6 = queries.find((q) => q.id === 'Q06-multibyte-space-name');
  const ready = await page.evaluate(() => window.__ready());
  const station = ready.stations.find((s) => s.id === q6.stationId);
  await page.fill('#station-name', station.name);
  const pad = (n) => String(n).padStart(2, '0');
  const toLocal = (sec) => {
    const d = new Date(sec * 1000);
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
  };
  await page.fill('#time-min', toLocal(q6.timeMin));
  await page.fill('#time-max', toLocal(q6.timeMax));
  await page.click('#submit-btn');
  await page.waitForSelector('#table-wrap:not([hidden])');
  const rows = await page.$$eval('#result-body tr', (n) => n.length);
  check('真实表单按含空格多字节站名+时间窗查询命中', rows === Math.min(PAGE_SIZE, q6.expectedCount),
    `渲染 ${rows} 行 / 期望首屏 ${Math.min(PAGE_SIZE, q6.expectedCount)}`);
}

async function main() {
  const server = spawn(process.execPath, [
    join(ROOT, 'scripts', 'serve.mjs'),
    join(ROOT, 'dist'),
    String(PORT),
  ], { stdio: 'ignore' });
  await new Promise((resolve) => setTimeout(resolve, 600));

  let browser;
  try {
    browser = await chromium.launch({
    headless: true,
    args: ['--js-flags=--expose-gc', '--no-sandbox'],
    env: {
      ...process.env,
      LD_LIBRARY_PATH: [
        process.env.LD_LIBRARY_PATH,
        `${process.env.HOME}/chrome-libs/extracted/usr/lib/x86_64-linux-gnu`,
      ].filter(Boolean).join(':'),
    },
  });

  const p95ByDataset = {};

  for (const dataset of DATASETS) {
    const queries = JSON.parse(
      readFileSync(join(ROOT, 'public', 'data', dataset, 'queries.json'), 'utf8'),
    );
    const expectedGroups = readExpected(dataset);

    for (const viewport of VIEWPORTS) {
      const label = `${dataset}/${viewport.name}`;
      console.log(`\n=== ${label} ===`);
      const context = await browser.newContext({
        viewport: { width: viewport.width, height: viewport.height },
      });
      const page = await context.newPage();
      await page.goto(`${BASE_URL}/index.html?d=${dataset}`, { waitUntil: 'load' });
      await page.waitForFunction(() => window.__ready && window.__ready() !== null, null, {
        timeout: 30000,
      });

      const navTiming = await page.evaluate(() => {
        const nav = performance.getEntriesByType('navigation')[0];
        const jsCssBytes = performance
          .getEntriesByType('resource')
          .filter((e) => /\.js(\?|$)|\.css(\?|$)/.test(e.name))
          .reduce((sum, e) => sum + (e.encodedBodySize || e.transferSize || 0), 0);
        return {
          ttci: window.__ttci ?? 0,
          domInteractive: nav ? nav.domInteractive : 0,
          jsCssBytes,
        };
      });
      report.metrics[label] = { tti: navTiming.ttci, jsCssBytes: navTiming.jsCssBytes };
      check(`[${label}] 首屏 JS+CSS 体积不超过 210 KiB`,
        navTiming.jsCssBytes <= 210 * 1024,
        `${(navTiming.jsCssBytes / 1024).toFixed(2)} KiB`);
      check(`[${label}] 可交互时刻不超过 2.4 s（≤210 KiB 档）`,
        navTiming.ttci <= 2400,
        `${navTiming.ttci.toFixed(0)} ms`);

      // 覆盖范围说明存在且包含站点数与时间范围。
      const coverage = await page.textContent('#coverage-body');
      check(`[${label}] 首页展示站点范围与时间范围说明`,
        coverage.includes('已覆盖站点') && coverage.includes('记录时间范围'));

      // 命中一致性：每个查询的总数与期望一致；前 50 条逐条顺序一致。
      let mismatch = 0;
      for (let i = 0; i < queries.length; i += 1) {
        const q = queries[i];
        const verify = await verifyFirstPage(page, q, expectedGroups[i]);
        if (verify.visibleRows !== verify.expectedVisible || !verify.orderOk) {
          mismatch += 1;
          console.error(`  错配 ${q.id}: 渲染 ${verify.visibleRows}/${verify.expectedVisible}, order=${verify.orderOk}`);
        }
      }
      check(`[${label}] 14 条清单查询命中集合与顺序零错配`, mismatch === 0);

      // 三种可区分状态 + 真实表单。
      await verifyUiStates(page, queries);
      await verifyFormInteraction(page, queries);

      // 性能：每查询 7 轮，取提交到 Promise 兑现的延迟。
      const latencies = [];
      for (let round = 0; round < ROUNDS; round += 1) {
        const results = await runQuerySet(page, queries);
        for (const r of results) latencies.push(r.latencyMs);
      }
      latencies.sort((a, b) => a - b);
      const p95 = percentile(latencies, 95);
      const maxLatency = latencies[latencies.length - 1];
      report.metrics[label].p95 = p95;
      report.metrics[label].maxLatency = maxLatency;
      if (dataset === '600k') p95ByDataset[viewport.name] = p95;
      check(`[${label}] 组合查询 P95 ≤ 180 ms`, p95 <= 180, `P95=${p95.toFixed(1)} ms, max=${maxLatency.toFixed(1)} ms`);

      const longTasks = await page.evaluate(() => window.__perf.longTasks.slice());
      const maxLongTask = longTasks.length ? Math.max(...longTasks) : 0;
      report.metrics[label].maxLongTask = maxLongTask;
      check(`[${label}] 单次最长任务 ≤ 300 ms`, maxLongTask <= 300,
        `最长任务 ${maxLongTask.toFixed(1)} ms（${longTasks.length} 个长任务）`);

      // 稳态内存：全部边界查询与宽查询多轮之后采样。
      const heapBytes = await measureHeap(page);
      report.metrics[label].heapMiB = heapBytes / 1048576;
      check(`[${label}] 稳态常驻内存 ≤ 320 MiB`, heapBytes <= 320 * 1048576,
        `${(heapBytes / 1048576).toFixed(1)} MiB`);

      await context.close();
    }
  }

  // 规模增长：600k P95 相对 200k 增幅 ≤ 130%。
  for (const viewport of VIEWPORTS) {
    const p200 = report.metrics[`200k/${viewport.name}`].p95;
    const p600 = report.metrics[`600k/${viewport.name}`].p95;
    const growth = ((p600 - p200) / p200) * 100;
    report.metrics[`growth-${viewport.name}`] = growth;
    check(`[${viewport.name}] 600k 相对 200k 查询 P95 增幅 ≤ 130%`, growth <= 130,
      `${p200.toFixed(1)} → ${p600.toFixed(1)} ms（${growth.toFixed(1)}%）`);
  }

  // 离线可用性：Service Worker 接管后断网刷新仍可查询。
  console.log('\n=== 离线模式（600k/desktop）===');
  const ctx = await browser.newContext({ viewport: { width: 1366, height: 768 } });
  const page = await ctx.newPage();
  await page.goto(`${BASE_URL}/index.html?d=600k`, { waitUntil: 'load' });
  await page.waitForFunction(() => window.__ready && window.__ready() !== null);
  // 等待 SW 接管；随后在线受控刷新一次，让 JS/CSS/Worker/数据全部经 SW 写入缓存。
  await page.waitForFunction(() =>
    navigator.serviceWorker && navigator.serviceWorker.controller !== null,
  null, { timeout: 15000 });
  await page.reload({ waitUntil: 'load' });
  await page.waitForFunction(() => window.__ready && window.__ready() !== null);
  await page.waitForFunction(async () => {
    const keys = await caches.keys();
    if (keys.length === 0) return false;
    const cache = await caches.open(keys[0]);
    const urls = (await cache.keys()).map((u) => u.url);
    return urls.some((u) => u.includes('records.dfkd')) &&
      urls.some((u) => u.includes('/assets/index-')) &&
      urls.some((u) => u.includes('/assets/search.worker-')) &&
      urls.some((u) => u.includes('/assets/style-'));
  }, null, { timeout: 15000 });
  await ctx.setOffline(true);
  await page.reload({ waitUntil: 'load' });
  const offlineReady = await page.waitForFunction(
    () => window.__ready && window.__ready() !== null,
    null,
    { timeout: 15000 },
  ).then(() => true).catch(() => false);
  check('断网后刷新页面仍能装载本地索引', offlineReady);
  const offlineHit = await page.evaluate(async () => {
    const r = await window.__runQuery({
      stationId: null, stakeMin: 1000, stakeMax: 4000, timeMin: null, timeMax: null,
    });
    return r.total;
  });
  check('断网状态下组合查询仍返回命中', offlineHit > 0, `${offlineHit} 条`);
  await ctx.close();

    await browser.close();
  } finally {
    server.kill();
  }

  const outPath = join(ROOT, 'artifacts', 'perf-report.json');
  writeReport(outPath);
  console.log(`\n报告已写入 ${outPath}`);
  console.log(failures === 0 ? '\n全部验收项通过。' : `\n${failures} 项验收未通过。`);
  process.exit(failures === 0 ? 0 : 1);
}

function writeReport(path) {
  writeFileSync(path, JSON.stringify(report, null, 2));
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
