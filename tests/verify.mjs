import { spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { chromium } from 'playwright-core';

const PORT = Number(process.env.TEST_PORT ?? 4792);
const ROOT = resolve(new URL('..', import.meta.url).pathname);
const pass = [];
const failures = [];

function check(condition, label, details = '') {
  if (condition) {
    pass.push(label);
    console.log(`PASS  ${label}${details ? ` — ${details}` : ''}`);
  } else {
    failures.push(`${label}${details ? ` — ${details}` : ''}`);
    console.error(`FAIL  ${label}${details ? ` — ${details}` : ''}`);
  }
}

function p95(values) {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.max(0, Math.ceil(sorted.length * 0.95) - 1)];
}

function findChrome() {
  const candidates = [
    process.env.CHROME_PATH,
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    '/home/zsl/feedback/uidfc5909d3-default-42/chrome-bin/chrome/chrome',
  ].filter(Boolean);
  return candidates.find((candidate) => existsSync(candidate));
}

function prepareBrowserLibs() {
  const candidates = [
    process.env.BROWSER_LIBS_PATH,
    '/home/zsl/feedback/uidfc5909d3-default-40/.browser-libs/lib',
    '/home/zsl/feedback/uidfc5909d3-default-84/.local/chromium-libs',
  ].filter(Boolean);
  const directory = candidates.find((candidate) => existsSync(candidate));
  if (!directory) return;
  process.env.LD_LIBRARY_PATH = process.env.LD_LIBRARY_PATH
    ? `${directory}:${process.env.LD_LIBRARY_PATH}`
    : directory;
}

async function waitForServer(url) {
  for (let attempt = 0; attempt < 80; attempt += 1) {
    try {
      const response = await fetch(url);
      if (response.ok) return;
    } catch {
      /* server starts below */
    }
    await new Promise((done) => setTimeout(done, 100));
  }
  throw new Error(`static server did not start at ${url}`);
}

async function throttle(context, page) {
  const cdp = await context.newCDPSession(page);
  await cdp.send('Network.enable');
  await cdp.send('Network.setCacheDisabled', { cacheDisabled: true });
  await cdp.send('Network.emulateNetworkConditions', {
    offline: false,
    latency: 120,
    downloadThroughput: 250_000,
    uploadThroughput: 125_000,
    connectionType: 'cellular3g',
  });
}

async function openScenario(browser, { width, height, scale }) {
  const context = await browser.newContext({ viewport: { width, height } });
  const page = await context.newPage();
  const pageErrors = [];
  page.on('pageerror', (error) => pageErrors.push(error.message));
  await throttle(context, page);
  const startedAt = Date.now();
  await page.goto(`http://127.0.0.1:${PORT}/?sheets=${scale}`, { waitUntil: 'domcontentloaded' });
  await page.waitForFunction(() => window.__tactileMap?.ready === true, null, { timeout: 15_000 });
  const wallMs = Date.now() - startedAt;
  const loaded = await page.evaluate(() => ({
    metrics: window.__tactileMap.getMetrics(),
    data: window.__tactileMap.getSheetData(),
    title: document.querySelector('#map-title')?.textContent,
  }));
  return { context, page, pageErrors, wallMs, ...loaded };
}

async function switchMany(page, ids) {
  const durations = [];
  for (const id of ids) {
    const sample = await page.evaluate(async (sheetId) => {
      const started = performance.now();
      const ok = await window.__tactileMap.switchSheet(sheetId);
      return { ok, duration: performance.now() - started };
    }, id);
    durations.push(sample.duration);
    check(sample.ok, `switch ${id}`, `${sample.duration.toFixed(1)} ms`);
  }
  return durations;
}

async function inspectSpecialStates(page) {
  const states = {};
  for (const id of ['H012', 'H024', 'H036']) {
    await page.evaluate((sheetId) => window.__tactileMap.switchSheet(sheetId), id);
    states[id] = await page.evaluate(() => ({
      state: document.querySelector('#state-banner')?.dataset.state,
      banner: document.querySelector('#state-banner')?.innerText,
      outlineKind: document.querySelector('#outline-layer [data-region-id]')?.getAttribute('data-outline-kind'),
      emptyBraille: document.querySelector('.braille-empty-text')?.textContent,
      missing: [...document.querySelectorAll('#map [data-traced="false"]')].map((node) => ({
        placementId: node.getAttribute('data-placement-id'),
        symbolRef: node.getAttribute('data-symbol-ref'),
      })),
      traced: document.querySelectorAll('#map [data-traced="true"]').length,
    }));
  }
  const distinct = new Set(Object.values(states).map((item) => item.state)).size;
  check(distinct === 3, 'three explicit special states are distinct', Object.values(states).map((item) => item.state).join(' / '));
  check(states.H012.state === 'empty-braille' && Boolean(states.H012.emptyBraille), 'empty braille is explicit and non-blank', states.H012.emptyBraille ?? '');
  check(states.H024.state === 'single-point' && states.H024.outlineKind === 'single-point', 'single-point outline is explicit and drawn');
  check(
    states.H036.state === 'missing-symbol' && states.H036.missing.some((item) => item.symbolRef === 'S99'),
    'missing symbol reference has explicit placeholder',
    JSON.stringify(states.H036.missing),
  );
  return states;
}

async function queryConsistency(page, sheetId, symbolRef) {
  const result = await page.evaluate(
    ({ selectedSheet, selectedSymbol }) => {
      const query = window.__tactileMap.queryTrace(selectedSheet, selectedSymbol);
      const dom = [...document.querySelectorAll('#map [data-placement-id]')].map((node) => ({
        placementId: node.getAttribute('data-placement-id'),
        symbolRef: node.getAttribute('data-symbol-ref'),
        points: JSON.parse(node.getAttribute('data-points') ?? '[]'),
        bbox: JSON.parse(node.getAttribute('data-bbox') ?? 'null'),
      }));
      return { query, dom, sheet: window.__tactileMap.getSheetData(selectedSheet) };
    },
    { selectedSheet: sheetId, selectedSymbol: symbolRef },
  );
  for (const match of result.query.matches) {
    const node = result.dom.find((item) => item.placementId === match.placementId);
    check(Boolean(node), `trace ${match.placementId} exists in preview`);
    if (!node) continue;
    check(JSON.stringify(node.points) === JSON.stringify(match.points), `trace ${match.placementId} points match preview`);
    check(JSON.stringify(node.bbox) === JSON.stringify(match.bbox), `trace ${match.placementId} bbox matches preview`, JSON.stringify(match.bbox));
    const placement = result.sheet.placements.find((item) => item.id === match.placementId);
    const sourcePoints =
      placement?.kind === 'point' ? [placement.point] : placement?.kind === 'line' || placement?.kind === 'area' ? placement.points : null;
    check(JSON.stringify(sourcePoints) === JSON.stringify(match.points), `trace ${match.placementId} points match source sheet data`);
  }
  return result.query;
}

prepareBrowserLibs();

const server = spawn(process.execPath, ['scripts/serve.mjs', '--port', String(PORT)], {
  cwd: ROOT,
  stdio: ['ignore', 'pipe', 'pipe'],
});
server.stdout.on('data', (chunk) => process.stdout.write(String(chunk)));
server.stderr.on('data', (chunk) => process.stderr.write(String(chunk)));

const executablePath = findChrome();
if (!executablePath) {
  console.error('No Chromium executable found. Set CHROME_PATH and run again.');
  server.kill('SIGTERM');
  process.exit(1);
}

let browser;
let desktop;
let mobile;
let compact;
const artifact = {};

try {
  await waitForServer(`http://127.0.0.1:${PORT}/data/manifest.json`);
  browser = await chromium.launch({
    headless: true,
    executablePath,
    args: ['--no-sandbox', '--disable-gpu', '--disable-dev-shm-usage'],
  });

  desktop = await openScenario(browser, { width: 1440, height: 900, scale: 240 });
  mobile = await openScenario(browser, { width: 480, height: 900, scale: 240 });
  compact = await openScenario(browser, { width: 1440, height: 900, scale: 70 });

  for (const [label, scenario] of [['desktop', desktop], ['mobile', mobile], ['compact', compact]]) {
    check(scenario.pageErrors.length === 0, `${label} has no page errors`, scenario.pageErrors.join(' | '));
    const initial = scenario.metrics.initial;
    const paths = initial.resources.map((entry) => new URL(entry.name).pathname);
    const sheetPaths = paths.filter((path) => path.startsWith('/data/sheets/'));
    const symbolPaths = paths.filter((path) => path.startsWith('/data/symbols/'));
    const loadedRefs = new Set(symbolPaths.map((path) => path.split('/').pop()?.replace('.json', '') ?? ''));
    check(sheetPaths.every((path) => path.includes('/H001/')), `${label} first screen loads current sheet only`, sheetPaths.join(', '));
    check([...loadedRefs].every((ref) => initial.referencedSymbols.includes(ref)), `${label} fetches no unreferenced symbol definitions`, [...loadedRefs].join(', '));
    check(!paths.some((path) => path.includes('/manifest')), `${label} defers the full sheet catalog`);
    check(initial.otherSheetResourceBytes === 0, `${label} other-sheet tracing bytes are zero`, String(initial.otherSheetResourceBytes));
    check(initial.unreferencedSymbolBytes === 0, `${label} unreferenced symbol bytes are zero`, String(initial.unreferencedSymbolBytes));
    check(initial.unrelatedScriptStyleBytes <= 10 * 1024, `${label} unrelated script/style bytes <= 10 KiB`, String(initial.unrelatedScriptStyleBytes));
    check(initial.firstScreenScriptStyleSymbolBytes <= 170 * 1024, `${label} first-screen script/style/symbol bytes <= 170 KiB`, `${(initial.firstScreenScriptStyleSymbolBytes / 1024).toFixed(1)} KiB`);
    check(initial.navToInteractiveMs <= 2000, `${label} nav-to-interactive <= 2.0 s`, `${initial.navToInteractiveMs.toFixed(1)} ms`);
    check(initial.firstScreenTracedSymbols >= 4, `${label} first screen traces at least 4 symbols`, String(initial.firstScreenTracedSymbols));
  }

  const growth = (compact.metrics.initial.firstScreenTotalBytes === 0)
    ? 1
    : (desktop.metrics.initial.firstScreenTotalBytes - compact.metrics.initial.firstScreenTotalBytes) / compact.metrics.initial.firstScreenTotalBytes;
  check(growth <= 0.25, '240-sheet first-screen bytes grow <= 25% over the 70-sheet scale', `${(growth * 100).toFixed(2)}%`);

  const sheetIds = Array.from({ length: 13 }, (_, index) => `H${String(index + 2).padStart(3, '0')}`);
  const desktopDurations = await switchMany(desktop.page, sheetIds);
  const mobileDurations = await switchMany(mobile.page, sheetIds);
  await desktop.page.waitForTimeout(250);
  await mobile.page.waitForTimeout(250);
  const desktopMetrics = await desktop.page.evaluate(() => window.__tactileMap.getMetrics());
  const mobileMetrics = await mobile.page.evaluate(() => window.__tactileMap.getMetrics());
  check(p95(desktopDurations) <= 260, 'desktop switch P95 <= 260 ms', `${p95(desktopDurations).toFixed(1)} ms`);
  check(p95(mobileDurations) <= 340, '480px switch P95 <= 340 ms', `${p95(mobileDurations).toFixed(1)} ms`);
  check(desktopMetrics.maxMainThreadTaskDuringSwitchMs <= 230, 'desktop longest switch task <= 230 ms', `${desktopMetrics.maxMainThreadTaskDuringSwitchMs} ms`);
  check(mobileMetrics.maxMainThreadTaskDuringSwitchMs <= 230, '480px longest switch task <= 230 ms', `${mobileMetrics.maxMainThreadTaskDuringSwitchMs} ms`);

  const queryDesktop = await queryConsistency(desktop.page, 'H014', 'S02');
  const queryMobile = await queryConsistency(mobile.page, 'H014', 'S02');
  check(JSON.stringify(queryDesktop) === JSON.stringify(queryMobile), 'trace lookup is identical across viewports');
  check(queryDesktop.count > 0, 'trace lookup returns rendered points and bbox', `${queryDesktop.count} matches`);

  const desktopSpecial = await inspectSpecialStates(desktop.page);
  const mobileSpecial = await inspectSpecialStates(mobile.page);
  check(
    JSON.stringify(Object.keys(desktopSpecial).map((key) => desktopSpecial[key].state)) ===
      JSON.stringify(Object.keys(mobileSpecial).map((key) => mobileSpecial[key].state)),
    'special-state counts are identical across viewports',
  );

  const norm = [
    ['H002', 'H003'],
    ['H004', 'H005'],
  ];
  for (const [first, second] of norm) {
    await desktop.page.evaluate((id) => window.__tactileMap.switchSheet(id), first);
    const before = await desktop.page.evaluate(() => {
      const rect = document.querySelector('#outline-layer [data-region-id]')?.getBoundingClientRect();
      return rect ? [rect.x, rect.y, rect.width, rect.height] : null;
    });
    await desktop.page.evaluate((id) => window.__tactileMap.switchSheet(id), second);
    const after = await desktop.page.evaluate(() => {
      const rect = document.querySelector('#outline-layer [data-region-id]')?.getBoundingClientRect();
      return rect ? [rect.x, rect.y, rect.width, rect.height] : null;
    });
    const maxShift = before && after ? Math.max(...before.map((value, index) => Math.abs(value - after[index]))) : Infinity;
    check(maxShift <= 5, `outline stays within 5 px across ${first} → ${second}`, `${maxShift.toFixed(2)} px`);
  }

  await mobile.page.evaluate(() => window.__tactileMap.switchSheet('H003'));
  const mobileVisibility = await mobile.page.evaluate(() => {
    const outline = document.querySelector('#outline-layer [data-region-id]')?.getBoundingClientRect();
    const braille = document.querySelector('#annotation-layer .braille-note')?.getBoundingClientRect();
    const visible = (rect) => Boolean(rect) && rect.left >= 0 && rect.top >= 0 && rect.right <= innerWidth && rect.bottom <= innerHeight;
    return {
      bothVisible: visible(outline) && visible(braille),
      outline: outline ? [outline.left, outline.top, outline.right, outline.bottom] : null,
      braille: braille ? [braille.left, braille.top, braille.right, braille.bottom] : null,
    };
  });
  check(mobileVisibility.bothVisible, '480×900 keeps contour and braille visible together', JSON.stringify(mobileVisibility));

  const finalDesktop = await desktop.page.evaluate(() => window.__tactileMap.getMetrics());
  const finalMobile = await mobile.page.evaluate(() => window.__tactileMap.getMetrics());
  check(finalDesktop.cumulativeLayoutShift <= 0.08, 'desktop post-interactive CLS <= 0.08', String(finalDesktop.cumulativeLayoutShift));
  check(finalMobile.cumulativeLayoutShift <= 0.12, '480px post-interactive CLS <= 0.12', String(finalMobile.cumulativeLayoutShift));
  check((finalDesktop.memoryMiB ?? 0) <= 240, 'desktop resident JS memory <= 240 MiB', `${finalDesktop.memoryMiB} MiB`);
  check((finalMobile.memoryMiB ?? 0) <= 240, '480px resident JS memory <= 240 MiB', `${finalMobile.memoryMiB} MiB`);

  artifact.desktop = {
    initial: desktop.metrics.initial,
    switchP95Ms: p95(desktopDurations),
    maxMainThreadTaskDuringSwitchMs: finalDesktop.maxMainThreadTaskDuringSwitchMs,
    cumulativeLayoutShift: finalDesktop.cumulativeLayoutShift,
    memoryMiB: finalDesktop.memoryMiB,
    queryMatches: queryDesktop.count,
  };
  artifact.mobile = {
    initial: mobile.metrics.initial,
    switchP95Ms: p95(mobileDurations),
    maxMainThreadTaskDuringSwitchMs: finalMobile.maxMainThreadTaskDuringSwitchMs,
    cumulativeLayoutShift: finalMobile.cumulativeLayoutShift,
    memoryMiB: finalMobile.memoryMiB,
    visibility: mobileVisibility,
  };
  artifact.compact70 = {
    initial: compact.metrics.initial,
    firstScreenGrowthVs240: growth,
  };
  artifact.results = { passed: pass.length, failed: failures.length, failures };

  await mkdir(resolve(ROOT, 'artifacts'), { recursive: true });
  await writeFile(resolve(ROOT, 'artifacts/runtime-metrics.json'), `${JSON.stringify(artifact, null, 2)}\n`);
  const bundleReport = JSON.parse(await readFile(resolve(ROOT, 'artifacts/bundle-report.json'), 'utf8').catch(() => '{}'));
  artifact.bundle = bundleReport;
  await writeFile(resolve(ROOT, 'artifacts/result.json'), `${JSON.stringify({ timestamp: new Date().toISOString(), passed: pass.length, failed: failures.length, failures }, null, 2)}\n`);
} catch (error) {
  failures.push(error instanceof Error ? error.stack ?? error.message : String(error));
  console.error(error);
} finally {
  await browser?.close().catch(() => undefined);
  server.kill('SIGTERM');
}

console.log(`\n${pass.length} checks passed; ${failures.length} failed.`);
if (failures.length > 0) process.exitCode = 1;
