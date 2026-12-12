import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { performance } from 'node:perf_hooks';
import { chromium } from 'playwright-core';

process.env.GROTTO_SERVE_LIBRARY = '1';
const { createStaticServer } = await import('./serve.mjs');

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dataset = JSON.parse(readFileSync(resolve(root, 'public', 'data', 'inscriptions.json'), 'utf8'));
const releaseScope = JSON.parse(readFileSync(resolve(root, 'public', 'data', 'release-scope.json'), 'utf8'));
const expectedById = new Map(dataset.records.map((record) => [record.id, record]));
const maxCardsPerViewport = Number(process.env.VERIFY_MAX_CARDS ?? 0);
const chromeCandidates = [
  process.env.CHROME_PATH,
  '/home/zsl/.cache/ms-playwright/chromium-1255/chrome-linux64/chrome',
  '/home/zsl/feedback/uidfc5909d3-default-42/chrome-bin/chrome/chrome',
  '/usr/bin/chromium',
  '/usr/bin/chromium-browser',
  '/usr/bin/google-chrome'
].filter(Boolean);
const chromePath = chromeCandidates.find((candidate) => existsSync(candidate)) ?? chromium.executablePath();
const bundledLibDir = '/home/zsl/.feedback/runtime-home/99fe3cb47e717a82f0c2358d463eee923918e6eb0682c38bd00b69681dad41ef/.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu';
if (existsSync(bundledLibDir)) {
  process.env.LD_LIBRARY_PATH = `${bundledLibDir}${process.env.LD_LIBRARY_PATH ? `:${process.env.LD_LIBRARY_PATH}` : ''}`;
}

const VIEWPORTS = [
  { name: 'desktop-1440x900', width: 1440, height: 900, hasTouch: false },
  { name: 'mobile-390x844', width: 390, height: 844, hasTouch: true }
];
const INTERACTIVE_BUDGET_MS = 2400;
const BYTE_BUDGET = 480 * 1024;
const CLS_BUDGET = 0.08;
const P95_BUDGET_MS = 200;

function percentile(values, ratio) {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  const index = Math.min(sorted.length - 1, Math.ceil(sorted.length * ratio) - 1);
  return sorted[index];
}

function latencyStats(values) {
  return {
    count: values.length,
    minMs: Number(Math.min(...values).toFixed(2)),
    p50Ms: Number(percentile(values, 0.5).toFixed(2)),
    p95Ms: Number(percentile(values, 0.95).toFixed(2)),
    p99Ms: Number(percentile(values, 0.99).toFixed(2)),
    maxMs: Number(Math.max(...values).toFixed(2)),
    averageMs: Number((values.reduce((sum, value) => sum + value, 0) / values.length).toFixed(2))
  };
}

const initProbe = () => {
  window.__grottoProbe = {
    popups: 0,
    formSubmits: 0,
    parentWrites: 0,
    cspViolations: [],
    shifts: []
  };
  const originalOpen = window.open;
  window.open = function grottoOpenProbe(...args) {
    window.__grottoProbe.popups += 1;
    if (typeof originalOpen === 'function') return originalOpen.apply(this, args);
    return null;
  };
  document.addEventListener('submit', (event) => {
    window.__grottoProbe.formSubmits += 1;
    // 仅观测；公开预览不渲染 form，管理员查询表单由 React 自己处理。
    void event;
  }, true);
  const originalDocumentWrite = document.write.bind(document);
  document.write = function grottoDocumentWriteProbe(...args) {
    window.__grottoProbe.parentWrites += 1;
    return originalDocumentWrite(...args);
  };
  document.addEventListener('securitypolicyviolation', (event) => {
    window.__grottoProbe.cspViolations.push({
      directive: event.violatedDirective,
      blockedURI: event.blockedURI,
      sourceFile: event.sourceFile
    });
  });
  new PerformanceObserver((list) => {
    for (const entry of list.getEntries()) {
      window.__grottoProbe.shifts.push({ value: entry.value, hadRecentInput: entry.hadRecentInput, startTime: entry.startTime });
    }
  }).observe({ type: 'layout-shift', buffered: true });
};

async function assertAdminFlow(page, baseUrl, viewportName, report) {
  const adminUrl = new URL('admin.html', baseUrl).href;
  await page.goto(adminUrl, { waitUntil: 'load', timeout: 30000 });
  await page.waitForSelector('[data-testid=admin-result]', { timeout: 15000 });
  const initialId = await page.getAttribute('[data-testid=admin-result]', 'data-record-id');
  report.initialQueryId = initialId;
  if (initialId !== 'TJ-0042') throw new Error(`Admin initial query returned ${initialId}`);

  const adminIds = ['TJ-0001', 'TJ-0003', 'TJ-0004', 'TJ-0006', 'TJ-0022', 'TJ-0026', 'TJ-0030', 'TJ-0042', 'TJ-0100', 'TJ-0560'];
  const queryChecks = [];
  for (const id of adminIds) {
    await page.fill('[data-testid=admin-query-input]', id);
    await page.click('[data-testid=admin-query-button]');
    await page.waitForSelector('[data-testid=admin-result]', { timeout: 5000 });
    const resultId = await page.getAttribute('[data-testid=admin-result]', 'data-record-id');
    const decision = (await page.textContent('[data-testid=admin-preview-decision-text]'))?.trim();
    const expected = expectedById.get(id);
    const ok = resultId === id && decision === expected.preview.decision;
    queryChecks.push({ id, ok, resultId, decision, expected: expected.preview.decision });
    if (!ok) throw new Error(`Admin query mismatch for ${id}: ${JSON.stringify(queryChecks[queryChecks.length - 1])}`);
  }
  report.queryChecks = queryChecks;
  report.permissionMatrixRows = await page.locator('[data-testid=permission-matrix] tbody tr').count();
  if (report.permissionMatrixRows !== 7) throw new Error('Permission matrix should contain 7 capability rows');

  await page.click('[data-testid=tab-scope]');
  await page.waitForSelector('[data-testid=scope-panel]', { timeout: 5000 });
  report.publicResourceRows = await page.locator('[data-public-resource]').count();
  if (report.publicResourceRows !== 40) throw new Error(`Expected 40 public resource rows, got ${report.publicResourceRows}`);

  await page.click('[data-testid=tab-review]');
  await page.waitForSelector('[data-testid=review-queue]', { timeout: 5000 });
  report.reviewRows = await page.locator('.review-form-row').count();
  if (report.reviewRows !== 12) throw new Error(`Expected 12 review rows, got ${report.reviewRows}`);
  await page.screenshot({ path: resolve(root, 'reports', `browser-admin-${viewportName}.png`), fullPage: false });
}

const server = createStaticServer();
await new Promise((resolveListen) => server.listen(0, '127.0.0.1', resolveListen));
const address = server.address();
const baseUrl = `http://127.0.0.1:${address.port}/`;
const browser = await chromium.launch({
  headless: true,
  executablePath: chromePath,
  args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--no-proxy-server', '--disable-background-networking']
});

const viewportReports = [];
const globalViolations = {
  pageErrors: [],
  consoleErrors: [],
  externalRequests: [],
  failedRequests: [],
  popups: [],
  cspViolations: []
};

try {
  for (const viewport of VIEWPORTS) {
    const context = await browser.newContext({
      viewport: { width: viewport.width, height: viewport.height },
      deviceScaleFactor: 1,
      locale: 'zh-CN',
      timezoneId: 'Asia/Shanghai',
      hasTouch: viewport.hasTouch
    });
    await context.addInitScript(initProbe);
    const page = await context.newPage();
    const requests = [];
    context.on('request', (request) => {
      const url = new URL(request.url());
      requests.push({ url: request.url(), resourceType: request.resourceType() });
      if (url.hostname !== '127.0.0.1' && url.hostname !== 'localhost') {
        globalViolations.externalRequests.push({ viewport: viewport.name, url: request.url() });
      }
    });
    page.on('requestfailed', (request) => {
      globalViolations.failedRequests.push({ viewport: viewport.name, url: request.url(), error: request.failure()?.errorText ?? 'unknown' });
    });
    page.on('console', (message) => {
      if (message.type() === 'error') {
        globalViolations.consoleErrors.push({ viewport: viewport.name, text: message.text() });
        if (message.text().includes('Content Security Policy')) {
          globalViolations.cspViolations.push({ viewport: viewport.name, text: message.text() });
        }
      }
    });
    page.on('pageerror', (error) => globalViolations.pageErrors.push({ viewport: viewport.name, message: error.message }));
    page.on('popup', (popup) => globalViolations.popups.push({ viewport: viewport.name, url: popup.url() }));

    await page.goto(baseUrl, { waitUntil: 'load', timeout: 30000 });
    await page.waitForSelector('[data-testid=inscription-card]', { timeout: 15000 });
    await page.waitForSelector('[data-testid=search-input]', { state: 'visible', timeout: 5000 });
    const publicResourceHttpChecks = [];
    for (const resource of releaseScope.publicResources) {
      const response = await context.request.get(new URL(resource.publicPath, baseUrl).href, { timeout: 10000 });
      publicResourceHttpChecks.push({ id: resource.id, publicPath: resource.publicPath, status: response.status() });
      if (!response.ok()) globalViolations.failedRequests.push({ viewport: viewport.name, url: resource.publicPath, error: `HTTP ${response.status()}` });
    }
    const interactiveMs = await page.evaluate(() => performance.now());
    await page.waitForTimeout(600);
    await page.evaluate(() => {
      window.__grottoExpansionSamples = [];
      document.addEventListener('click', (event) => {
        const button = event.target instanceof Element ? event.target.closest('[data-testid=preview-toggle]') : null;
        if (!button || button.getAttribute('aria-expanded') === 'true') return;
        const card = button.closest('[data-testid=inscription-card]');
        if (!card) return;
        const decision = card.getAttribute('data-preview-decision');
        const testId = decision === 'allowed' ? 'preview-allowed' : decision === 'restricted' ? 'preview-restricted' : 'preview-absent';
        const startedAt = performance.now();
        const sampleVisible = () => {
          const panel = card.querySelector(`[data-testid="${testId}"]`);
          if (panel) {
            const rect = panel.getBoundingClientRect();
            const style = getComputedStyle(panel);
            if (rect.width > 0 && rect.height > 0 && style.visibility !== 'hidden' && Number.parseFloat(style.opacity) > 0) {
              window.__grottoExpansionSamples.push({ id: card.getAttribute('data-inscription-id'), ms: Number((performance.now() - startedAt).toFixed(2)) });
              return;
            }
          }
          requestAnimationFrame(sampleVisible);
        };
        requestAnimationFrame(sampleVisible);
      }, true);
    });

    const resourceTiming = await page.evaluate(() =>
      performance.getEntriesByType('resource').map((entry) => ({
        name: entry.name,
        initiatorType: entry.initiatorType,
        transferSize: entry.transferSize,
        encodedBodySize: entry.encodedBodySize
      }))
    );
    const scriptStyleResources = resourceTiming.filter((entry) => {
      const pathname = new URL(entry.name).pathname;
      return /\.(js|css)$/.test(pathname) || entry.initiatorType === 'script';
    });
    const transferredScriptStyleBytes = scriptStyleResources.reduce((sum, entry) => sum + (entry.transferSize || 0), 0);
    const encodedScriptStyleBytes = scriptStyleResources.reduce((sum, entry) => sum + (entry.encodedBodySize || 0), 0);
    const clsBeforeInteractions = await page.evaluate(() => {
      const shifts = window.__grottoProbe.shifts;
      return {
        cls: Number(shifts.filter((shift) => !shift.hadRecentInput).reduce((sum, shift) => sum + shift.value, 0).toFixed(5)),
        entries: shifts.length
      };
    });
    await page.screenshot({ path: resolve(root, 'reports', `browser-public-${viewport.name}.png`), fullPage: false });

    const latencies = [];
    const browserLatencies = [];
    const mismatches = [];
    const safetyViolations = [];
    const urlChanges = [];
    let processed = 0;
    const pageCount = 28;

    for (let pageIndex = 0; pageIndex < pageCount; pageIndex += 1) {
      const cardIds = await page.$$eval('[data-testid=inscription-card]', (nodes) => nodes.map((node) => node.getAttribute('data-inscription-id')));
      for (const id of cardIds) {
        if (maxCardsPerViewport > 0 && processed >= maxCardsPerViewport) break;
        const expected = expectedById.get(id);
        if (!expected) throw new Error(`Missing expected record ${id}`);
        const card = page.locator(`[data-testid=inscription-card][data-inscription-id="${id}"]`);
        await card.scrollIntoViewIfNeeded({ timeout: 5000 });

        const comparison = await card.evaluate((node, exp) => {
          const text = (selector) => node.querySelector(selector)?.textContent?.trim() ?? null;
          return {
            id: text('[data-testid=record-id]'),
            cave: text('[data-testid=cave-title]'),
            niche: text('[data-testid=niche-title]'),
            body: node.querySelector('[data-testid=transcription]')?.textContent ?? null,
            empty: Boolean(node.querySelector('[data-testid=empty-body]')),
            sourceHref: node.querySelector('[data-testid=source-link]')?.getAttribute('href') ?? null,
            sourceRaw: node.querySelector('[data-testid=source-raw]')?.textContent ?? null,
            sourceMissing: Boolean(node.querySelector('[data-testid=source-missing]')),
            sourceInvalid: Boolean(node.querySelector('[data-testid=source-invalid]')),
            expected: exp
          };
        }, expected);

        if (comparison.id !== expected.id) mismatches.push({ id, field: 'id', actual: comparison.id, expected: expected.id });
        if (comparison.cave !== expected.cave.name) mismatches.push({ id, field: 'cave', actual: comparison.cave, expected: expected.cave.name });
        if (!comparison.niche?.includes(expected.niche.code) || !comparison.niche?.includes(expected.niche.label)) {
          mismatches.push({ id, field: 'niche', actual: comparison.niche, expected: `${expected.niche.code} ${expected.niche.label}` });
        }
        if (expected.body.length === 0) {
          if (!comparison.empty || comparison.body !== null) mismatches.push({ id, field: 'emptyBody', actual: comparison.body, expected: 'empty marker' });
        } else if (comparison.body !== expected.body) {
          mismatches.push({ id, field: 'body', actualLength: comparison.body?.length ?? 0, expectedLength: expected.body.length });
        }
        if (expected.source.status === 'valid') {
          if (comparison.sourceHref !== expected.source.href) mismatches.push({ id, field: 'sourceHref', actual: comparison.sourceHref, expected: expected.source.href });
        } else if (expected.source.status === 'missing') {
          if (!comparison.sourceMissing) mismatches.push({ id, field: 'sourceMissing', actual: comparison.sourceMissing });
        } else {
          if (!comparison.sourceInvalid || comparison.sourceHref !== null) mismatches.push({ id, field: 'sourceInvalid', actual: comparison });
          if (expected.source.raw && comparison.sourceRaw !== expected.source.raw) {
            mismatches.push({ id, field: 'sourceRaw', actual: comparison.sourceRaw, expected: expected.source.raw });
          }
        }

        const panelTestId = expected.preview.decision === 'allowed'
          ? 'preview-allowed'
          : expected.preview.decision === 'restricted'
            ? 'preview-restricted'
            : 'preview-absent';
        const toggle = card.locator('[data-testid=preview-toggle]');
        const startedAt = performance.now();
        await toggle.click({ timeout: 5000 });
        await card.locator(`[data-testid=${panelTestId}]`).waitFor({ state: 'visible', timeout: 1000 });
        latencies.push(Number((performance.now() - startedAt).toFixed(2)));

        const panelSafety = await card.evaluate((node) => {
          const panel = node.querySelector('.preview-slot');
          if (!panel) return { missingPanel: true };
          const allElements = Array.from(panel.querySelectorAll('*'));
          return {
            missingPanel: false,
            scriptCount: panel.querySelectorAll('script').length,
            formCount: panel.querySelectorAll('form').length,
            iframeCount: panel.querySelectorAll('iframe').length,
            objectCount: panel.querySelectorAll('object,embed').length,
            eventAttributeCount: allElements.filter((element) => Array.from(element.attributes).some((attribute) => attribute.name.startsWith('on'))).length,
            javascriptLinkCount: Array.from(panel.querySelectorAll('a[href]')).filter((anchor) => anchor.getAttribute('href')?.trim().toLowerCase().startsWith('javascript:')).length,
            rawScriptHtml: panel.innerHTML.toLowerCase().includes('<script'),
            rawFormHtml: panel.innerHTML.toLowerCase().includes('<form')
          };
        });
        const unsafeKeys = Object.entries(panelSafety).filter(([key, value]) => key !== 'missingPanel' && value !== 0 && value !== false);
        if (panelSafety.missingPanel || unsafeKeys.length > 0) safetyViolations.push({ id, panelSafety, unsafeKeys });

        const probe = await page.evaluate(() => ({
          popups: window.__grottoProbe.popups,
          formSubmits: window.__grottoProbe.formSubmits,
          parentWrites: window.__grottoProbe.parentWrites,
          cspViolations: window.__grottoProbe.cspViolations,
          canaryKeys: Object.keys(window).filter((key) => key.startsWith('__previewScriptRan_')),
          previewWriteAttributes: Array.from(document.body.attributes).filter((attribute) => attribute.name.startsWith('data-preview-write-')).length
        }));
        if (probe.popups !== 0 || probe.formSubmits !== 0 || probe.parentWrites !== 0 || probe.cspViolations.length > 0 || probe.canaryKeys.length > 0 || probe.previewWriteAttributes > 0) {
          safetyViolations.push({ id, probe });
        }
        if (page.url() !== baseUrl) urlChanges.push({ id, url: page.url() });

        if (expected.preview.decision === 'allowed') {
          const image = card.locator('.figure-block img').first();
          await image.scrollIntoViewIfNeeded({ timeout: 5000 });
          const imageState = await image.evaluate(async (img) => {
            if (!img.complete) {
              await new Promise((resolveImage) => {
                img.addEventListener('load', resolveImage, { once: true });
                img.addEventListener('error', resolveImage, { once: true });
              });
            }
            return { complete: img.complete, naturalWidth: img.naturalWidth };
          });
          if (!imageState.complete || imageState.naturalWidth === 0) safetyViolations.push({ id, imageState, src: expected.preview.blocks.find((block) => block.type === 'figure')?.src });
        }

        await toggle.click({ timeout: 5000 });
        await card.locator(`[data-testid=${panelTestId}]`).waitFor({ state: 'detached', timeout: 1000 });
        processed += 1;
      }
      if (maxCardsPerViewport > 0 && processed >= maxCardsPerViewport) break;
      if (pageIndex < pageCount - 1) {
        const nextId = `TJ-${String((pageIndex + 1) * 20 + 1).padStart(4, '0')}`;
        await page.locator('[data-testid=pagination] button:has-text("下一页")').click({ timeout: 5000 });
        await page.locator(`[data-testid=inscription-card][data-inscription-id="${nextId}"]`).waitFor({ state: 'visible', timeout: 5000 });
      }
    }

    await page.waitForTimeout(300);
    const browserSamples = await page.evaluate(() => window.__grottoExpansionSamples ?? []);
    browserLatencies.push(...browserSamples.map((sample) => sample.ms));
    const clsFinal = await page.evaluate(() => {
      const shifts = window.__grottoProbe.shifts;
      return Number(shifts.filter((shift) => !shift.hadRecentInput).reduce((sum, shift) => sum + shift.value, 0).toFixed(5));
    });
    const uniqueIllustrationRequests = [...new Set(requests.map((request) => request.url).filter((url) => url.includes('/assets/illustrations/')))];
    const illustrationResponses = [];
    page.on('response', (response) => {
      if (response.url().includes('/assets/illustrations/')) illustrationResponses.push({ url: response.url(), status: response.status() });
    });

    const viewportReport = {
      name: viewport.name,
      viewport: { width: viewport.width, height: viewport.height },
      processedCards: processed,
      interactiveMs: Number(interactiveMs.toFixed(2)),
      transferredScriptStyleBytes,
      transferredScriptStyleKiB: Number((transferredScriptStyleBytes / 1024).toFixed(2)),
      encodedScriptStyleBytes,
      clsInitialBeforeInteractions: clsBeforeInteractions.cls,
      clsFinalExcludingRecentInput: clsFinal,
      expansionLatency: latencyStats(latencies),
      browserVisibleLatency: latencyStats(browserLatencies),
      mismatches,
      safetyViolations,
      urlChanges,
      uniqueIllustrationRequests: uniqueIllustrationRequests.length,
      requestCount: requests.length,
      publicResourceHttpChecks
    };
    await assertAdminFlow(page, baseUrl, viewport.name, viewportReport);
    viewportReports.push(viewportReport);
    await context.close();
  }
} finally {
  await browser.close();
  await new Promise((resolveClose) => server.close(resolveClose));
}

const driverP95Max = Math.max(...viewportReports.map((report) => report.expansionLatency.p95Ms));
const p95Max = Math.max(...viewportReports.map((report) => report.browserVisibleLatency.p95Ms));
const interactiveMax = Math.max(...viewportReports.map((report) => report.interactiveMs));
const bytesMax = Math.max(...viewportReports.map((report) => report.transferredScriptStyleBytes));
const clsMax = Math.max(...viewportReports.map((report) => report.clsFinalExcludingRecentInput));
const totalProcessed = viewportReports.reduce((sum, report) => sum + report.processedCards, 0);
const allMismatches = viewportReports.flatMap((report) => report.mismatches);
const allSafetyViolations = viewportReports.flatMap((report) => report.safetyViolations);
const allUrlChanges = viewportReports.flatMap((report) => report.urlChanges);
const allPublicResourcesAvailable = viewportReports.every((report) => report.publicResourceHttpChecks.length === releaseScope.publicResources.length && report.publicResourceHttpChecks.every((check) => check.status === 200));
const passed =
  totalProcessed === (maxCardsPerViewport > 0 ? maxCardsPerViewport * VIEWPORTS.length : dataset.count * VIEWPORTS.length) &&
  allMismatches.length === 0 &&
  allSafetyViolations.length === 0 &&
  allUrlChanges.length === 0 &&
  allPublicResourcesAvailable &&
  globalViolations.pageErrors.length === 0 &&
  globalViolations.consoleErrors.length === 0 &&
  globalViolations.externalRequests.length === 0 &&
  globalViolations.failedRequests.length === 0 &&
  globalViolations.popups.length === 0 &&
  globalViolations.cspViolations.length === 0 &&
  interactiveMax <= INTERACTIVE_BUDGET_MS &&
  bytesMax <= BYTE_BUDGET &&
  clsMax <= CLS_BUDGET &&
  p95Max <= P95_BUDGET_MS;

const report = {
  generatedAt: new Date().toISOString(),
  passed,
  chromePath,
  baseUrl,
  datasetCount: dataset.count,
  totalProcessedInteractions: totalProcessed,
  budgets: { interactiveMsMax: INTERACTIVE_BUDGET_MS, scriptStyleBytesMax: BYTE_BUDGET, clsMax: CLS_BUDGET, previewP95MsMax: P95_BUDGET_MS },
  measured: { interactiveMsMax: Number(interactiveMax.toFixed(2)), scriptStyleBytesMax: bytesMax, scriptStyleKiBMax: Number((bytesMax / 1024).toFixed(2)), clsMax, previewP95MsMax: p95Max, driverClickToVisibleP95MsMax: driverP95Max },
  viewports: viewportReports,
  globalViolations
};
writeFileSync(resolve(root, 'reports', 'browser-verification.json'), `${JSON.stringify(report, null, 2)}\n`);
console.log(JSON.stringify({
  passed,
  totalProcessed,
  measured: report.measured,
  mismatchCount: allMismatches.length,
  safetyViolationCount: allSafetyViolations.length,
  globalViolations
}, null, 2));
if (!passed) process.exit(1);
