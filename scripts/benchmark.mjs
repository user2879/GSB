import { spawn } from 'node:child_process';
import { existsSync, readFileSync, readdirSync } from 'node:fs';
import { mkdir, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { chromium } from 'playwright';

const BASE = process.env.BENCH_URL ?? 'http://127.0.0.1:5179/';
const results = [];
let server = null;

function p95(values) {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * 0.95) - 1)];
}

function discoverChromium() {
  const candidates = [
    process.env.CHROME_PATH,
    chromium.executablePath(),
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
  ].filter(Boolean);
  const cacheRoots = [join(process.env.HOME ?? '', '.cache', 'ms-playwright'), '/home/zsl/.cache/ms-playwright'];
  for (const cacheRoot of cacheRoots) {
    if (!existsSync(cacheRoot)) continue;
    for (const directory of readdirSync(cacheRoot)) {
      if (!directory.startsWith('chromium-')) continue;
      candidates.push(join(cacheRoot, directory, 'chrome-linux64', 'chrome'));
      candidates.push(join(cacheRoot, directory, 'chrome-linux', 'chrome'));
    }
  }
  for (const feedbackDirectory of readdirSync('/home/zsl/feedback', { withFileTypes: true })
    .filter((entry) => entry.isDirectory())
    .map((entry) => join('/home/zsl/feedback', entry.name))) {
    const browserLibs = join(feedbackDirectory, '.browser-libs', 'root', 'usr', 'lib', 'x86_64-linux-gnu');
    if (existsSync(join(browserLibs, 'libnspr4.so'))) {
      process.env.LD_LIBRARY_PATH = [browserLibs, join(browserLibs, 'nss'), process.env.LD_LIBRARY_PATH]
        .filter(Boolean).join(':');
      break;
    }
  }
  return candidates.find((candidate) => candidate && existsSync(candidate));
}

async function ensureServer() {
  try {
    const response = await fetch(BASE);
    if (response.ok) return;
  } catch {}
  server = spawn(process.execPath, [join(process.cwd(), 'scripts/serve.mjs'), '--port', '5179'], {
    stdio: 'ignore',
    detached: false,
  });
  for (let attempt = 0; attempt < 80; attempt += 1) {
    try {
      if ((await fetch(BASE)).ok) return;
    } catch {}
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error('本地静态服务未启动');
}

const longText = readFileSync(join(process.cwd(), 'data/score-400k.txt'), 'utf8');
const shortText = readFileSync(join(process.cwd(), 'data/score-short.txt'), 'utf8');

async function installProbes(page) {
  await page.evaluate(() => {
    window.__bench = { cls: 0, shifts: [], firstAt: null, completeAt: null };
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        if (!entry.hadRecentInput) {
          window.__bench.cls += entry.value;
          window.__bench.shifts.push({ value: entry.value, sources: entry.sources?.length ?? 0 });
        }
      }
    }).observe({ type: 'layout-shift', buffered: true });
    document.addEventListener('practice:first-phrase', () => {
      window.__bench.firstAt = performance.now();
    }, { once: true });
    document.addEventListener('practice:complete', () => {
      window.__bench.completeAt = performance.now();
    }, { once: true });
  });
}

async function dispatchPaste(page, text) {
  await page.evaluate((source) => {
    const area = document.querySelector('#score-input');
    area.focus();
    const clipboard = new DataTransfer();
    clipboard.setData('text/plain', source);
    area.dispatchEvent(new ClipboardEvent('paste', {
      bubbles: true,
      cancelable: true,
      clipboardData: clipboard,
    }));
  }, text);
}

async function waitComplete(page) {
  await page.waitForFunction(() => window.__practiceMetrics?.completeMs !== null, undefined, { timeout: 12000 });
}

async function sampleRects(page) {
  return page.evaluate(() => {
    const card = document.querySelector('[data-testid="phrase-item"]');
    const marker = document.querySelector('[data-testid="progress-marker"]');
    const title = document.querySelector('[data-testid="phrase-title"]');
    const measure = document.querySelector('[data-testid="measure-number"]');
    return {
      card: card?.getBoundingClientRect().toJSON() ?? null,
      marker: marker?.getBoundingClientRect().toJSON() ?? null,
      title: title?.textContent ?? null,
      measure: measure?.textContent ?? null,
      markerText: marker?.textContent?.replace(/\s+/g, ' ').trim() ?? null,
      inViewport: Boolean(card && card.getBoundingClientRect().top < innerHeight && card.getBoundingClientRect().bottom > 0),
    };
  });
}

async function runPasteCase(browser, viewport, label, text) {
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  const pageErrors = [];
  page.on('pageerror', (error) => pageErrors.push(error.message));
  await page.goto(BASE, { waitUntil: 'domcontentloaded' });
  await page.waitForFunction(() => window.__practicePage?.ready === true && document.querySelector('#app')?.dataset.ready === 'true');
  await installProbes(page);
  const before = await page.evaluate(() => ({ progress: window.__practicePage.getProgress(), resources: performance.getEntriesByType('resource').map((entry) => ({ url: entry.name, type: entry.initiatorType, bytes: entry.encodedBodySize })), paint: performance.getEntriesByType('paint').map((entry) => ({ name: entry.name, startTime: entry.startTime })) }));
  const navigation = await page.evaluate(() => {
    const entry = performance.getEntriesByType('navigation')[0];
    return entry ? { domContentLoaded: entry.domContentLoadedEventEnd, load: entry.loadEventEnd } : null;
  });

  await dispatchPaste(page, text);
  await page.waitForFunction(() => window.__practiceMetrics?.firstPhraseMs !== null, undefined, { timeout: 3000 });
  const firstRect = await sampleRects(page);
  await waitComplete(page);
  await page.waitForTimeout(80);
  const afterRect = await sampleRects(page);
  const client = await page.evaluate(() => ({
    metrics: window.__practiceMetrics,
    status: window.__practicePage.getStatus(),
    progress: window.__practicePage.getProgress(),
    phrases: window.__practicePage.getPhrases(),
    cards: document.querySelectorAll('[data-testid="phrase-item"]').length,
    marker: document.querySelector('[data-testid="progress-marker"]')?.dataset,
    warning: !document.querySelector('[data-testid="progress-warning"]')?.hidden,
    cls: window.__bench.cls,
    bench: window.__bench,
    resources: performance.getEntriesByType('resource').map((entry) => ({ url: entry.name, type: entry.initiatorType, bytes: entry.encodedBodySize })),
    interactive: Number(document.querySelector('#app')?.dataset.interactiveMs ?? 0),
  }));
  await page.screenshot({ path: `reports/paste-${label}-${viewport.width}x${viewport.height}.png` });

  const entryBytes = client.resources
    .filter((resource) => /\.(js|css)(?:$|\?)/.test(resource.url))
    .reduce((sum, resource) => sum + resource.bytes, 0);
  const duplicateBytes = (() => {
    const seen = new Map();
    let duplicate = 0;
    for (const resource of client.resources) {
      if (!/\.(js|css)(?:$|\?)/.test(resource.url)) continue;
      if (seen.has(resource.url)) duplicate += resource.bytes;
      seen.set(resource.url, true);
    }
    return duplicate;
  })();
  const rectShift = firstRect.card && afterRect.card
    ? Math.abs(firstRect.card.left - afterRect.card.left) + Math.abs(firstRect.card.top - afterRect.card.top)
    : null;
  const markerShift = firstRect.marker && afterRect.marker
    ? Math.abs(firstRect.marker.left - afterRect.marker.left) + Math.abs(firstRect.marker.top - afterRect.marker.top)
    : null;

  const result = {
    label,
    viewport,
    firstPhraseMs: client.metrics.firstPhraseMs,
    completeMs: client.metrics.completeMs,
    maxVisibleGapMs: client.metrics.maxVisibleGapMs,
    phraseCount: client.phrases.length,
    cardCount: client.cards,
    progressBefore: before.progress,
    progressAfter: client.progress,
    marker: client.marker,
    progressWarning: client.warning,
    cls: client.cls,
    rectShift,
    markerShift,
    firstPhraseInViewport: firstRect.inViewport,
    firstTitle: firstRect.title,
    firstMeasure: firstRect.measure,
    interactiveMs: client.interactive,
    navigation,
    entryBytes,
    duplicateBytes,
    pageErrors,
    resources: client.resources,
  };
  await context.close();
  return result;
}

async function runInteractionCase(browser, viewport) {
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  await page.goto(BASE, { waitUntil: 'domcontentloaded' });
  await page.waitForFunction(() => window.__practicePage?.ready === true);
  await page.evaluate(() => {
    window.__clickBench = { samples: [], clicked: 0 };
    const clickOnce = () => {
      if (window.__practiceMetrics.completeMs !== null) return;
      const started = performance.now();
      const target = window.__clickBench.clicked % 2 === 0
        ? document.querySelector('#play-toggle')
        : document.querySelector('#next-phrase');
      target?.click();
      window.__clickBench.clicked += 1;
      requestAnimationFrame(() => {
        window.__clickBench.samples.push(performance.now() - started);
        if (window.__practiceMetrics.completeMs === null) setTimeout(clickOnce, 12);
      });
    };
    clickOnce();
  });
  await dispatchPaste(page, longText);
  await waitComplete(page);
  const samples = await page.evaluate(() => window.__clickBench.samples);
  await context.close();
  return {
    viewport,
    samples,
    count: samples.length,
    p95: p95(samples),
    max: samples.length ? Math.max(...samples) : 0,
  };
}

async function runMissingProgressCase(browser, viewport) {
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  await page.goto(BASE, { waitUntil: 'domcontentloaded' });
  await page.waitForFunction(() => window.__practicePage?.ready === true);
  await page.evaluate(() => window.__practicePage.setProgress('phrase-b', 13));
  await dispatchPaste(page, '@@phrase id=other title="另一句"\n[1] S: C4 D4 E4 F4\n[2] S: G4 A4 B4 C5');
  await waitComplete(page);
  const state = await page.evaluate(() => ({
    warning: !document.querySelector('[data-testid="progress-warning"]')?.hidden,
    warningText: document.querySelector('[data-testid="progress-warning"]')?.textContent?.replace(/\s+/g, ' ').trim(),
    marker: { ...document.querySelector('[data-testid="progress-marker"]')?.dataset },
    progress: window.__practicePage.getProgress(),
    activeCards: document.querySelectorAll('.phrase-card.is-active').length,
  }));
  await context.close();
  return state;
}

await ensureServer();
await mkdir('reports', { recursive: true });
const executablePath = discoverChromium();
const browser = await chromium.launch({
  headless: true,
  executablePath,
  args: ['--no-sandbox', '--disable-dev-shm-usage'],
});

try {
  for (const viewport of [{ width: 1280, height: 800 }, { width: 480, height: 900 }]) {
    results.push(await runPasteCase(browser, viewport, 'long', longText));
  }
  results.push(await runPasteCase(browser, { width: 1280, height: 800 }, 'short', shortText));
  results.push(await runPasteCase(browser, { width: 480, height: 900 }, 'short', shortText));
  const interactions = await runInteractionCase(browser, { width: 1280, height: 800 });
  const missing = await runMissingProgressCase(browser, { width: 1280, height: 800 });
  const wideLong = results.find((item) => item.label === 'long' && item.viewport.width === 1280);
  const narrowLong = results.find((item) => item.label === 'long' && item.viewport.width === 480);
  const short = results.find((item) => item.label === 'short' && item.viewport.width === 1280);
  const checks = [
    { name: '1280 长谱首句 ≤ 400ms', ok: wideLong.firstPhraseMs <= 400, detail: `${wideLong.firstPhraseMs.toFixed(1)} ms` },
    { name: '1280 长谱全量 ≤ 8s', ok: wideLong.completeMs <= 8000, detail: `${wideLong.completeMs.toFixed(1)} ms` },
    { name: '处理期可见变化间隔 ≤ 200ms', ok: wideLong.maxVisibleGapMs <= 200, detail: `${wideLong.maxVisibleGapMs.toFixed(1)} ms` },
    { name: '首句 ≤150ms 时交互 P95 ≤ 250ms', ok: interactions.p95 <= 250, detail: `${interactions.p95.toFixed(1)} ms / ${interactions.count} 次` },
    { name: '1 KiB 首句 ≤ 120ms', ok: short.firstPhraseMs <= 120, detail: `${short.firstPhraseMs.toFixed(1)} ms` },
    { name: '首屏 JS+CSS ≤ 180 KiB', ok: wideLong.entryBytes <= 180 * 1024, detail: `${(wideLong.entryBytes / 1024).toFixed(1)} KiB` },
    { name: '首屏脚本样式重复字节为 0', ok: wideLong.duplicateBytes === 0, detail: `${wideLong.duplicateBytes} B` },
    { name: '两视口首句内容和小节序号一致', ok: wideLong.firstTitle === narrowLong.firstTitle && wideLong.firstMeasure === narrowLong.firstMeasure, detail: `${wideLong.firstTitle} / ${wideLong.firstMeasure}` },
    { name: '两视口首句与锚点位移 ≤ 0.02', ok: wideLong.cls <= 0.02 && narrowLong.cls <= 0.02 && wideLong.rectShift <= 1 && wideLong.markerShift <= 1 && narrowLong.rectShift <= 1 && narrowLong.markerShift <= 1, detail: `CLS ${wideLong.cls.toFixed(4)} / ${narrowLong.cls.toFixed(4)}; px ${wideLong.rectShift?.toFixed(2)} / ${wideLong.markerShift?.toFixed(2)}` },
    { name: '长谱进度按乐句标识保持', ok: wideLong.progressAfter?.phraseId === 'phrase-b' && wideLong.progressAfter?.measure === 13, detail: JSON.stringify(wideLong.progressAfter) },
    { name: '长谱乐句数与 DOM 一致', ok: wideLong.phraseCount === wideLong.cardCount && wideLong.phraseCount > 500, detail: `${wideLong.phraseCount} / ${wideLong.cardCount}` },
    { name: '缺失乐句时明确提示且不串句', ok: missing.warning && missing.marker['phraseId'] === 'phrase-b' && missing.marker.state === 'missing' && missing.activeCards === 0, detail: missing.warningText ?? '' },
    { name: '页面错误为 0', ok: results.every((item) => item.pageErrors.length === 0), detail: results.flatMap((item) => item.pageErrors).join('; ') || '0' },
  ];
  const report = { generatedAt: new Date().toISOString(), checks, results, interactions, missing };
  await writeFile('reports/benchmark.json', `${JSON.stringify(report, null, 2)}\n`, 'utf8');
  for (const check of checks) console.log(`${check.ok ? 'PASS' : 'FAIL'}  ${check.name} — ${check.detail}`);
  console.log(`\nreport: reports/benchmark.json`);
  if (checks.some((check) => !check.ok)) process.exitCode = 1;
} finally {
  await browser.close();
  if (server) server.kill('SIGTERM');
}
