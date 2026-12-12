#!/usr/bin/env node
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { mkdir, readFile, readdir, stat, writeFile } from 'node:fs/promises';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright-core';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(scriptDir, '..');
const distDir = path.join(root, 'dist');
const reportDir = path.join(root, 'reports');
const viewports = [
  { name: 'desktop-1440x900', width: 1440, height: 900, clsBudget: 0.1 },
  { name: 'mobile-390x844', width: 390, height: 844, clsBudget: 0.15 },
];
const failures = [];
const checks = [];
const redrawSamples = [];

function check(condition, label, detail = undefined) {
  const passed = Boolean(condition);
  checks.push({ label, passed, detail });
  if (!passed) failures.push({ label, detail });
  return passed;
}

function percentile(values, ratio) {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((left, right) => left - right);
  return sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * ratio) - 1)];
}

function requestJson(url) {
  return new Promise((resolve, reject) => {
    const request = http.get(url, (response) => {
      let body = '';
      response.setEncoding('utf8');
      response.on('data', (chunk) => { body += chunk; });
      response.on('end', () => resolve({ status: response.statusCode ?? 0, body }));
    });
    request.on('error', reject);
    request.setTimeout(5000, () => request.destroy(new Error(`timeout: ${url}`)));
  });
}

async function freePort() {
  const server = net.createServer();
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const port = server.address().port;
  await new Promise((resolve) => server.close(resolve));
  return port;
}

async function waitForServer(baseUrl) {
  const deadline = Date.now() + 10000;
  while (Date.now() < deadline) {
    try {
      const response = await requestJson(baseUrl);
      if (response.status === 200) return;
    } catch {
      // The child process may still be binding its socket.
    }
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error('Static server did not become ready.');
}

async function chromiumLibraryDirectory() {
  const candidates = [
    process.env.CHROMIUM_LIBS,
    '/home/zsl/.feedback/runtime-home/99fe3cb47e717a82f0c2358d463eee923918e6eb0682c38bd00b69681dad41ef/.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu',
  ];
  const runtimeHome = '/home/zsl/.feedback/runtime-home';
  if (existsSync(runtimeHome)) {
    for (const directory of await readdir(runtimeHome)) {
      candidates.push(path.join(runtimeHome, directory, '.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu'));
    }
  }
  return candidates.find((candidate) => candidate && existsSync(path.join(candidate, 'libnspr4.so'))) ?? null;
}

async function chromiumExecutable() {
  const candidates = [
    process.env.CHROME_PATH,
    chromium.executablePath(),
    '/home/zsl/.cache/ms-playwright/chromium-1255/chrome-linux64/chrome',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
  ];
  return candidates.find((candidate) => candidate && existsSync(candidate));
}

function expectedDescription(volume) {
  return volume.description.length > 0
    ? volume.description
    : '卷册说明为空：馆方原始资料未提供文字说明。';
}

function functionUrl(baseUrl, absolutePath) {
  return new URL(absolutePath.replace(/^\/+/, ''), baseUrl).href;
}

async function fetchJson(baseUrl, relativePath) {
  const response = await requestJson(functionUrl(baseUrl, relativePath));
  if (response.status !== 200) throw new Error(`HTTP ${response.status} for ${relativePath}`);
  return JSON.parse(response.body);
}

async function releaseBundleBytes() {
  const audit = JSON.parse(await readFile(path.join(root, 'artifacts', 'release-audit.json'), 'utf8'));
  return audit.initialScriptAndStyleBytes;
}

async function compareCardsToPayload(page, payload) {
  const actual = await page.locator('[data-testid="volume-card"]').evaluateAll((cards) => cards.map((card) => ({
    id: card.dataset.volumeId,
    sheetNumber: card.dataset.sheetNumber,
    title: card.querySelector('.card-title')?.textContent ?? '',
    era: card.querySelector('[data-testid="volume-era"]')?.textContent ?? '',
    description: card.querySelector('[data-testid="volume-description"]')?.textContent ?? '',
    noThumbnailText: card.querySelector('[data-testid="thumbnail-missing"]')?.textContent ?? '',
    thumbnails: [...card.querySelectorAll('[data-testid="thumbnail"]')].map((figure) => ({
      ordinal: Number(figure.dataset.thumbnailIndex),
      missing: Boolean(figure.querySelector('[data-testid="thumbnail-missing"]')),
      source: figure.querySelector('img')?.getAttribute('src') ?? null,
    })),
    scrollWidth: card.scrollWidth,
    clientWidth: card.clientWidth,
  })));

  check(actual.length === payload.volumes.length, `result count ${payload.sheetNumber}`, {
    actual: actual.length,
    expected: payload.volumes.length,
  });
  for (const expectedVolume of payload.volumes) {
    const card = actual.find((candidate) => candidate.id === expectedVolume.id);
    if (!check(card, `result card exists ${expectedVolume.id}`)) continue;
    check(card.sheetNumber === expectedVolume.sheetNumber, `sheet ownership ${expectedVolume.id}`, card.sheetNumber);
    check(card.title === expectedVolume.title, `title ownership ${expectedVolume.id}`, card.title);
    check(card.era === expectedVolume.era, `era ownership ${expectedVolume.id}`, card.era);
    check(card.description === expectedDescription(expectedVolume), `description ownership ${expectedVolume.id}`);
    check(card.scrollWidth <= card.clientWidth + 1, `card horizontal overflow ${expectedVolume.id}`, {
      scrollWidth: card.scrollWidth,
      clientWidth: card.clientWidth,
    });
    if (expectedVolume.thumbnails.length === 0) {
      check(card.thumbnails.length === 0, `no invented thumbnail ${expectedVolume.id}`);
      check(card.noThumbnailText.includes('未提供缩略图'), `explicit no-thumbnail hint ${expectedVolume.id}`);
      continue;
    }
    check(card.thumbnails.length === expectedVolume.thumbnails.length, `thumbnail count ${expectedVolume.id}`);
    for (const expectedThumbnail of expectedVolume.thumbnails) {
      const thumbnail = card.thumbnails.find((candidate) => candidate.ordinal === expectedThumbnail.ordinal);
      if (!check(thumbnail, `thumbnail ordinal ${expectedVolume.id}/${expectedThumbnail.ordinal}`)) continue;
      check(thumbnail.missing === expectedThumbnail.missing, `thumbnail missing state ${expectedVolume.id}/${expectedThumbnail.ordinal}`);
      check(thumbnail.source === expectedThumbnail.src, `thumbnail ownership ${expectedVolume.id}/${expectedThumbnail.ordinal}`, thumbnail.source);
    }
  }
  return actual;
}

async function inspectNetwork(page, baseUrl) {
  const requests = [];
  const failed = [];
  page.on('request', (request) => requests.push(request.url()));
  page.on('requestfailed', (request) => failed.push({ url: request.url(), error: request.failure()?.errorText }));
  page.on('response', (response) => {
    if (response.status() >= 400) failed.push({ url: response.url(), status: response.status() });
  });
  await page.goto(baseUrl, { waitUntil: 'load' });
  await page.waitForFunction(() => document.documentElement.dataset.appReady === 'true', null, { timeout: 15000 });
  await page.waitForLoadState('networkidle');
  const origin = new URL(baseUrl).origin;
  const external = requests.filter((requestUrl) => !requestUrl.startsWith(origin) && !requestUrl.startsWith('data:'));
  const missing = [];
  for (const requestUrl of requests) {
    if (!requestUrl.startsWith(origin)) continue;
    const pathname = decodeURIComponent(new URL(requestUrl).pathname);
    const file = path.join(distDir, pathname === '/' ? 'index.html' : pathname.replace(/^\/+/, ''));
    if (!existsSync(file)) missing.push(requestUrl);
  }
  return { requests, failed, external, missing, origin };
}

const chromeLibDir = await chromiumLibraryDirectory();
if (chromeLibDir) {
  process.env.LD_LIBRARY_PATH = `${chromeLibDir}${process.env.LD_LIBRARY_PATH ? `:${process.env.LD_LIBRARY_PATH}` : ''}`;
}
const executablePath = await chromiumExecutable();
assert.ok(executablePath, 'No Chromium executable available');
assert.ok(existsSync(path.join(distDir, 'index.html')), 'Run npm run build before browser verification');
await mkdir(reportDir, { recursive: true });

const port = await freePort();
const baseUrl = `http://127.0.0.1:${port}/`;
const server = spawn(process.execPath, [path.join(scriptDir, 'serve.mjs'), 'dist', String(port)], {
  cwd: root,
  stdio: ['ignore', 'pipe', 'pipe'],
});
let serverError = '';
server.stderr.on('data', (chunk) => { serverError += chunk.toString(); });
await waitForServer(baseUrl);

const index = JSON.parse(await readFile(path.join(distDir, 'data', 'index.json'), 'utf8'));
const sheetCache = new Map();
async function sheetFor(sheetNumber) {
  if (sheetCache.has(sheetNumber)) return sheetCache.get(sheetNumber);
  const entry = index.sheets.find((sheet) => sheet.sheetNumber === sheetNumber);
  if (!entry) throw new Error(`No sheet ${sheetNumber}`);
  const payload = await fetchJson(baseUrl, entry.file);
  sheetCache.set(sheetNumber, payload);
  return payload;
}
const allPayloads = [];
for (const entry of index.sheets) allPayloads.push(await sheetFor(entry.sheetNumber));
const allVolumes = allPayloads.flatMap((payload) => payload.volumes);
const emptyVolume = allVolumes.find((volume) => volume.description.length === 0 && volume.thumbnails.length === 0);
const missingVolume = allVolumes.find((volume) => volume.thumbnails.some((thumbnail) => thumbnail.missing));
const duplicateVolume = allVolumes.find((volume) => {
  const sources = volume.thumbnails.map((thumbnail) => thumbnail.src).filter(Boolean);
  return new Set(sources).size < sources.length;
});
const multiThumbVolume = allVolumes.find((volume) => volume.thumbnails.length >= 3) ?? allVolumes.find((volume) => volume.thumbnails.length >= 2);
const allPresentVolume = allVolumes.find((volume) => volume.thumbnails.length > 0 && volume.thumbnails.every((thumbnail) => !thumbnail.missing)) ?? multiThumbVolume;
const defaultSheet = index.sheets.find((sheet) => sheet.volumeCount >= 3) ?? index.sheets[0];
const bundleBytes = await releaseBundleBytes();

const browser = await chromium.launch({
  headless: true,
  executablePath,
  args: [
    '--no-sandbox',
    '--disable-setuid-sandbox',
    '--disable-dev-shm-usage',
    '--disable-gpu',
    '--no-proxy-server',
    '--proxy-bypass-list=*',
    '--disable-background-networking',
  ],
});

const browserReport = {
  generatedAt: new Date().toISOString(),
  executable: path.basename(executablePath),
  bundleBytes,
  baseUrl,
  viewports: [],
  checks,
  failures,
  redraw: null,
};

try {
  for (const viewport of viewports) {
    const context = await browser.newContext({
      viewport: { width: viewport.width, height: viewport.height },
      locale: 'zh-CN',
      timezoneId: 'Asia/Shanghai',
      hasTouch: viewport.width <= 500,
    });
    const page = await context.newPage();
    await page.addInitScript(() => {
      window.__atlasProbe = { shifts: [], readyAt: null };
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (!entry.hadRecentInput) window.__atlasProbe.shifts.push({ value: entry.value, at: entry.startTime });
        }
      }).observe({ type: 'layout-shift', buffered: true });
      window.addEventListener('atlas:ready', (event) => {
        window.__atlasProbe.readyAt = event.detail.at;
      }, { once: true });
    });
    const network = await inspectNetwork(page, baseUrl);
    const initial = await page.locator('[data-testid="volume-card"]').evaluateAll((cards) => cards.map((card) => {
      const bounds = card.getBoundingClientRect();
      return {
        id: card.dataset.volumeId,
        visible: bounds.bottom > 0 && bounds.top < window.innerHeight && bounds.right > 0 && bounds.left < window.innerWidth,
        hasDescription: Boolean(card.querySelector('[data-testid="volume-description"]')?.textContent?.trim()),
        hasThumbnailPlaceholder: Boolean(card.querySelector('img, [data-testid="thumbnail-placeholder"], [data-testid="thumbnail-missing"]')),
        bounds: { top: bounds.top, bottom: bounds.bottom, left: bounds.left, right: bounds.right },
      };
    }));
    const readyAt = await page.evaluate(() => window.__atlasProbe.readyAt ?? window.__COLLECTION_ATLAS_READY__?.at ?? 0);
    check(initial.length >= 8, `${viewport.name} initial card count`, initial.length);
    check(initial.slice(0, 8).every((card) => card.visible), `${viewport.name} first eight cards visible`, initial.slice(0, 8));
    check(initial.slice(0, 8).every((card) => card.hasDescription), `${viewport.name} first eight descriptions present`);
    check(initial.slice(0, 8).every((card) => card.hasThumbnailPlaceholder), `${viewport.name} first eight thumbnail placeholders present`);
    check(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth + 1), `${viewport.name} no horizontal page overflow`);
    check(readyAt <= 1500, `${viewport.name} interactive before 1.5s`, readyAt);

    const shiftCountBeforeSearch = await page.evaluate(() => window.__atlasProbe.shifts.length);
    await page.fill('[data-testid="search-input"]', defaultSheet.sheetNumber);
    await page.click('[data-testid="search-submit"]');
    await page.waitForSelector('html[data-search-complete="true"]', { timeout: 10000 });
    await page.waitForTimeout(250);
    const searchPayload = await sheetFor(defaultSheet.sheetNumber);
    const cards = await compareCardsToPayload(page, searchPayload);
    const cls = await page.evaluate((fromIndex) => window.__atlasProbe.shifts.slice(fromIndex).reduce((sum, entry) => sum + entry.value, 0), shiftCountBeforeSearch);
    check(cls <= viewport.clsBudget, `${viewport.name} first-search CLS`, cls);
    check(network.external.length === 0, `${viewport.name} zero external requests`, network.external);
    check(network.failed.length === 0, `${viewport.name} zero failed requests`, network.failed);
    check(network.missing.length === 0, `${viewport.name} zero requests outside publish files`, network.missing);

    if (emptyVolume) {
      await page.evaluate((sheetNumber) => window.__COLLECTION_ATLAS__?.search(sheetNumber), emptyVolume.sheetNumber);
      await page.waitForTimeout(100);
      const emptyCard = page.locator(`[data-testid="volume-card"][data-volume-id="${emptyVolume.id}"]`);
      check((await emptyCard.textContent())?.includes('卷册说明为空'), `${viewport.name} explicit empty-description hint`);
    }
    if (missingVolume) {
      await page.evaluate((sheetNumber) => window.__COLLECTION_ATLAS__?.search(sheetNumber), missingVolume.sheetNumber);
      await page.waitForTimeout(100);
      const missingCard = page.locator(`[data-testid="volume-card"][data-volume-id="${missingVolume.id}"]`);
      check((await missingCard.locator('[data-testid="thumbnail-missing"]').first().isVisible()), `${viewport.name} explicit missing-thumbnail hint`);
    }
    if (duplicateVolume) {
      await page.evaluate((sheetNumber) => window.__COLLECTION_ATLAS__?.search(sheetNumber), duplicateVolume.sheetNumber);
      await page.waitForTimeout(100);
      const duplicateCard = page.locator(`[data-testid="volume-card"][data-volume-id="${duplicateVolume.id}"]`);
      const duplicateSources = await duplicateCard.locator('[data-testid="thumbnail"] img').evaluateAll((images) => images.map((image) => image.getAttribute('src')));
      check(new Set(duplicateSources).size < duplicateSources.length, `${viewport.name} preserves duplicate thumbnail references`, duplicateSources);
    }

    const readerPayload = await sheetFor(multiThumbVolume.sheetNumber);
    await page.evaluate((sheetNumber) => window.__COLLECTION_ATLAS__?.search(sheetNumber), multiThumbVolume.sheetNumber);
    await page.waitForTimeout(100);
    const activeCard = page.locator(`[data-testid="volume-card"][data-volume-id="${multiThumbVolume.id}"]`);
    await activeCard.evaluate((element) => element.scrollIntoView({ block: 'center', behavior: 'instant' }));
    await page.waitForTimeout(80);
    const cardBefore = await activeCard.boundingBox();
    await activeCard.click();
    await page.waitForSelector('#reader:not([hidden])');
    const readerBefore = await page.locator('#reader').boundingBox();
    const nextThumbButton = page.locator('#next-thumb');
    if (await nextThumbButton.isEnabled()) {
      const thumbTitleBefore = await page.locator('#reader-thumb-title').textContent();
      await nextThumbButton.click();
      await page.waitForTimeout(50);
      const thumbTitleAfter = await page.locator('#reader-thumb-title').textContent();
      check(thumbTitleBefore !== thumbTitleAfter, `${viewport.name} thumbnail flip updates the visible title`);
    }
    await page.locator('[data-testid="next-volume"]').click();
    await page.waitForTimeout(250);
    const readerAfter = await page.locator('#reader').boundingBox();
    const cardAfter = await activeCard.boundingBox();
    const readerDelta = readerBefore && readerAfter
      ? Math.max(Math.abs(readerAfter.x - readerBefore.x), Math.abs(readerAfter.y - readerBefore.y))
      : Infinity;
    const cardDelta = cardBefore && cardAfter
      ? Math.max(Math.abs(cardAfter.x - cardBefore.x), Math.abs(cardAfter.y - cardBefore.y))
      : Infinity;
    check(readerDelta <= 6, `${viewport.name} reader position stable after volume flip`, readerDelta);
    check(cardDelta <= 6, `${viewport.name} current card position stable after volume flip`, cardDelta);
    check(await page.locator('#reader').isVisible(), `${viewport.name} reader remains visible after volume flip`);
    check(Boolean(cardAfter && cardAfter.y >= 0 && cardAfter.y + cardAfter.height <= viewport.height), `${viewport.name} selected card remains in the visible area`, cardAfter);
    check(readerPayload.volumes.some((volume) => volume.id === multiThumbVolume.id), `${viewport.name} reader data owner exists`);
    await page.locator('#reader-close').click();

    await page.evaluate((volumeId) => window.__COLLECTION_ATLAS__?.openVolume(volumeId), multiThumbVolume.id);
    await page.waitForSelector('#reader:not([hidden])');
    const thumbButtons = await page.locator('#reader-thumb-strip button').count();
    if (thumbButtons >= 2) {
      for (let index = 0; index < 12; index += 1) {
        const elapsed = await page.evaluate(async () => new Promise((resolve) => {
          const button = document.querySelector('#next-thumb:not(:disabled), #prev-thumb:not(:disabled)');
          window.addEventListener('atlas:redraw', (event) => resolve(event.detail.elapsed), { once: true });
          if (button instanceof HTMLButtonElement) button.click();
          else resolve(Number.POSITIVE_INFINITY);
        }));
        if (Number.isFinite(elapsed)) redrawSamples.push(elapsed);
      }
    }

    const cdp = await context.newCDPSession(page);
    await cdp.send('Performance.enable');
    const performanceMetrics = await cdp.send('Performance.getMetrics');
    const metricMap = Object.fromEntries(performanceMetrics.metrics.map((metric) => [metric.name, metric.value]));
    const domCounters = await cdp.send('Memory.getDOMCounters');

    await page.screenshot({ path: path.join(reportDir, `browser-${viewport.name}.png`), fullPage: false });
    browserReport.viewports.push({
      viewport,
      readyAt,
      cls,
      initialCardCount: initial.length,
      resultCardCount: cards.length,
      bundleBytes,
      jsHeapUsedBytes: metricMap.JSHeapUsedSize ?? null,
      documents: domCounters.documents,
      nodes: domCounters.nodes,
      network: {
        requestCount: network.requests.length,
        external: network.external.length,
        failed: network.failed.length,
        outsidePublish: network.missing.length,
      },
    });
    await context.close();

    const failureContext = await browser.newContext({
      viewport: { width: viewport.width, height: viewport.height },
      locale: 'zh-CN',
      timezoneId: 'Asia/Shanghai',
      hasTouch: viewport.width <= 500,
    });
    const failurePage = await failureContext.newPage();
    await failurePage.route('**/thumbs/*.svg', (route) => route.abort('failed'));
    await failurePage.goto(baseUrl, { waitUntil: 'load' });
    await failurePage.waitForFunction(() => document.documentElement.dataset.appReady === 'true');
    await failurePage.evaluate((sheetNumber) => window.__COLLECTION_ATLAS__?.search(sheetNumber), allPresentVolume.sheetNumber);
    await failurePage.waitForSelector('html[data-search-complete="true"]');
    await failurePage.waitForTimeout(500);
    const failureCard = failurePage.locator(`[data-testid="volume-card"][data-volume-id="${allPresentVolume.id}"]`);
    const cardHint = failureCard.locator('[data-testid="thumbnail-missing"]').first();
    check(await cardHint.isVisible(), `${viewport.name} runtime image failure shows card hint`);
    check(((await cardHint.textContent()) ?? '').includes('缩略图缺失'), `${viewport.name} runtime card hint is recognizable`);
    await failureCard.click();
    await failurePage.waitForSelector('#reader:not([hidden])');
    await failurePage.waitForTimeout(400);
    const readerHint = failurePage.locator('[data-testid="reader-thumbnail-missing"]').first();
    check(await readerHint.isVisible(), `${viewport.name} runtime image failure shows reader hint`);
    await failureContext.close();
  }

  const throttleContext = await browser.newContext({ viewport: { width: 390, height: 844 }, locale: 'zh-CN' });
  const throttlePage = await throttleContext.newPage();
  await throttlePage.addInitScript(() => {
    window.__atlasThrottle = { shifts: [], readyAt: 0 };
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) if (!entry.hadRecentInput) window.__atlasThrottle.shifts.push(entry.value);
    }).observe({ type: 'layout-shift', buffered: true });
    window.addEventListener('atlas:ready', (event) => { window.__atlasThrottle.readyAt = event.detail.at; }, { once: true });
  });
  const cdp = await throttleContext.newCDPSession(throttlePage);
  await cdp.send('Network.enable');
  await cdp.send('Network.emulateNetworkConditions', {
    offline: false,
    latency: 150,
    downloadThroughput: 200_000,
    uploadThroughput: 100_000,
    connectionType: 'cellular3g',
  });
  await throttlePage.goto(baseUrl, { waitUntil: 'load' });
  await throttlePage.waitForFunction(() => document.documentElement.dataset.appReady === 'true', null, { timeout: 15000 });
  const throttleReadyAt = await throttlePage.evaluate(() => window.__atlasThrottle.readyAt || window.__COLLECTION_ATLAS_READY__?.at || 0);
  const throttledInitialCount = await throttlePage.locator('[data-testid="volume-card"]').count();
  const shiftBefore = await throttlePage.evaluate(() => window.__atlasThrottle.shifts.length);
  await throttlePage.fill('[data-testid="search-input"]', defaultSheet.sheetNumber);
  await throttlePage.click('[data-testid="search-submit"]');
  await throttlePage.waitForSelector('html[data-search-complete="true"]', { timeout: 15000 });
  await throttlePage.waitForTimeout(250);
  const throttleSearchAt = await throttlePage.evaluate(() => window.__COLLECTION_ATLAS_METRICS__?.firstSearchMs ?? 0);
  const throttleCls = await throttlePage.evaluate((fromIndex) => window.__atlasThrottle.shifts.slice(fromIndex).reduce((sum, value) => sum + value, 0), shiftBefore);
  check(throttleReadyAt <= 1500, 'throttled interactive before 1.5s', throttleReadyAt);
  check(throttleSearchAt <= 2000, 'throttled first search before 2.0s', throttleSearchAt);
  check(throttleCls <= 0.15, 'throttled first-search CLS', throttleCls);
  check(throttledInitialCount >= 8, 'throttled initial card count', throttledInitialCount);
  browserReport.throttled = { readyAt: throttleReadyAt, searchAt: throttleSearchAt, cls: throttleCls, initialCardCount: throttledInitialCount };
  await throttleContext.close();

  const sensitivePaths = [
    '/data/debug/catalog.js.map',
    '/data/internal/digitization-notes.json',
    '/data/volumes.source.json',
    '/data/release-scope.json',
    '/data/source-directory-index.json',
    '/catalog.js.map',
  ];
  const sensitiveResponses = [];
  for (const sensitivePath of sensitivePaths) {
    const response = await requestJson(`${baseUrl}${sensitivePath.slice(1)}`);
    sensitiveResponses.push({ path: sensitivePath, status: response.status });
    check(response.status === 404, `sensitive path is not public: ${sensitivePath}`, response.status);
  }
  browserReport.sensitiveResponses = sensitiveResponses;

  const redrawP50 = percentile(redrawSamples, 0.5);
  check(redrawSamples.length >= 6, 'redraw samples collected', redrawSamples.length);
  check(redrawP50 <= 80, 'redraw median within 80ms', redrawP50);
  check(bundleBytes <= 190 * 1024, 'initial JS+CSS within 190KiB', bundleBytes);
  browserReport.redraw = {
    count: redrawSamples.length,
    p50Ms: redrawP50,
    maxMs: redrawSamples.length > 0 ? Math.max(...redrawSamples) : null,
    samples: redrawSamples,
  };
} catch (error) {
  failures.push({ label: 'unexpected verification error', detail: error instanceof Error ? error.stack : String(error) });
} finally {
  await browser.close();
  server.kill('SIGTERM');
  await new Promise((resolve) => server.once('exit', resolve));
}

const passed = failures.length === 0;
browserReport.passed = passed;
browserReport.serverError = serverError;
await writeFile(path.join(reportDir, 'browser-verification.json'), `${JSON.stringify(browserReport, null, 2)}\n`);
console.log(JSON.stringify({
  passed,
  checks: checks.length,
  failed: failures.length,
  failures,
  redraw: browserReport.redraw,
  throttled: browserReport.throttled,
}, null, 2));
if (!passed) process.exitCode = 1;
