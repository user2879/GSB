import { access, mkdir, readFile, readdir, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright';
import { startStaticServer } from './serve.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const REPORT_DIR = path.join(ROOT, 'reports');
const VIEWPORTS = [
  { width: 1366, height: 768 },
  { width: 480, height: 900 },
];
const MAX_TTI_MS = 2400;
const MAX_MEMORY_MIB = 200;
const MAX_CLS = 0.05;
const MAX_POSITION_DEVIATION_PX = 2;

async function exists(file) {
  try {
    await access(file);
    return true;
  } catch {
    return false;
  }
}

async function chromiumCandidates() {
  const candidates = [];
  if (process.env.CHROMIUM_EXECUTABLE) candidates.push(process.env.CHROMIUM_EXECUTABLE);
  if (process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE) candidates.push(process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE);
  try {
    const fallback = chromium.executablePath();
    if (fallback) candidates.push(fallback);
  } catch {
    // Playwright may not have a downloaded browser in this home.
  }
  const runtimeHome = '/home/zsl/.feedback/runtime-home';
  try {
    for (const runtime of await readdir(runtimeHome, { withFileTypes: true })) {
      if (!runtime.isDirectory()) continue;
      const cache = path.join(runtimeHome, runtime.name, '.cache', 'ms-playwright');
      let versions = [];
      try {
        versions = await readdir(cache, { withFileTypes: true });
      } catch {
        continue;
      }
      for (const version of versions) {
        if (!version.isDirectory() || !version.name.startsWith('chromium-')) continue;
        const base = path.join(cache, version.name);
        for (const child of ['chrome-linux64', 'chrome-linux']) {
          candidates.push(path.join(base, child, 'chrome'));
        }
      }
    }
  } catch {
    // Not every environment uses the feedback runtime home.
  }
  const unique = [...new Set(candidates)];
  const found = [];
  for (const candidate of unique) {
    if (await exists(candidate)) found.push(candidate);
  }
  return found;
}

async function prepareBrowserEnvironment(executable) {
  const runtimeRoot = executable.includes('/.cache/ms-playwright/')
    ? executable.slice(0, executable.indexOf('/.cache/ms-playwright/'))
    : null;
  const libraryDirectories = [];
  if (runtimeRoot) {
    const libs = path.join(runtimeRoot, '.local', 'chromium-libs', 'extracted');
    for (const directory of [
      path.join(libs, 'usr', 'lib', 'x86_64-linux-gnu'),
      path.join(libs, 'lib', 'x86_64-linux-gnu'),
      path.join(libs, 'usr', 'lib'),
      path.join(libs, 'lib'),
    ]) {
      if (await exists(directory)) libraryDirectories.push(directory);
    }
  }
  if (libraryDirectories.length) {
    process.env.LD_LIBRARY_PATH = [...libraryDirectories, process.env.LD_LIBRARY_PATH ?? '']
      .filter(Boolean)
      .join(':');
  }
}

async function launchBrowser() {
  const candidates = await chromiumCandidates();
  const failures = [];
  for (const executable of candidates) {
    try {
      await prepareBrowserEnvironment(executable);
      const browser = await chromium.launch({
        executablePath: executable,
        headless: true,
        args: ['--no-sandbox', '--disable-dev-shm-usage', '--font-render-hinting=none'],
      });
      return { browser, executable };
    } catch (error) {
      failures.push({ executable, message: error instanceof Error ? error.message.split('\n')[0] : String(error) });
    }
  }
  throw new Error(`无法启动 Chromium：${JSON.stringify(failures)}`);
}

function allowedHostNames(hosts) {
  const result = new Set();
  for (const entry of hosts) {
    const raw = String(entry).trim();
    if (!raw) continue;
    try {
      const url = new URL(raw.includes('://') ? raw : `https://${raw}`);
      result.add(url.host.toLowerCase());
      result.add(url.hostname.toLowerCase());
    } catch {
      // Ignore malformed allowlist entries; the runtime policy does the same.
    }
  }
  return result;
}

function requestHostAllowed(url, pageOrigin, hosts) {
  if (url.origin === pageOrigin) return true;
  if (url.protocol !== 'http:' && url.protocol !== 'https:') return false;
  const host = url.host.toLowerCase();
  const hostname = url.hostname.toLowerCase();
  return hosts.has(host) || (url.port === '' && hosts.has(hostname));
}

async function inspectPage(page, expected, hostAllowlist, viewport) {
  await page.waitForSelector('html[data-ready="true"]', { timeout: 60000 });
  const ttiMs = Number((await page.evaluate(() => performance.now())).toFixed(2));
  const navigationTiming = await page.evaluate(() => {
    const navigation = performance.getEntriesByType('navigation')[0];
    const resources = performance.getEntriesByType('resource').map((entry) => ({
      name: new URL(entry.name).pathname,
      duration: Number(entry.duration.toFixed(2)),
      transferSize: entry.transferSize,
      encodedBodySize: entry.encodedBodySize,
      decodedBodySize: entry.decodedBodySize,
    }));
    return {
      domContentLoaded: navigation ? Number(navigation.domContentLoadedEventEnd.toFixed(2)) : null,
      loadEventEnd: navigation ? Number(navigation.loadEventEnd.toFixed(2)) : null,
      responseEnd: navigation ? Number(navigation.responseEnd.toFixed(2)) : null,
      resources,
    };
  });
  await page.waitForFunction(() => Array.from(document.images).every((image) => image.complete), null, { timeout: 30000 }).catch(() => undefined);
  await page.waitForTimeout(150);

  const client = await page.context().newCDPSession(page);
  await client.send('Performance.enable');
  const cdpMetrics = await client.send('Performance.getMetrics');
  const metricMap = new Map(cdpMetrics.metrics.map((metric) => [metric.name, metric.value]));

  const result = await page.evaluate(({ expectedEntries, imageHosts, linkHosts, viewportSize }) => {
    const cards = Array.from(document.querySelectorAll('.condition-card'));
    const violations = [];
    const addViolation = (kind, detail) => {
      if (violations.length < 80) violations.push({ kind, detail });
    };
    const expectedByOrder = new Map(expectedEntries.map((entry) => [Number(entry.sourceOrder ?? expectedEntries.indexOf(entry) + 1), entry]));

    const normalizedHosts = new Set();
    for (const entry of [...imageHosts, ...linkHosts]) {
      try {
        const url = new URL(String(entry).includes('://') ? String(entry) : `https://${entry}`);
        normalizedHosts.add(url.host.toLowerCase());
        normalizedHosts.add(url.hostname.toLowerCase());
      } catch {
        // ignore
      }
    }

    let eventAttributes = 0;
    let unsafeUrlAttributes = 0;
    let forbiddenElements = 0;
    let missingSourceMarkers = 0;
    let mismatchedEntries = 0;
    let emptyCount = 0;
    let singleTextCount = 0;
    let duplicateAttributeFailures = 0;
    const structureTotals = { lists: 0, listItems: 0, tables: 0, tableCells: 0, emphasis: 0 };
    const offsets = [];
    const emphasis = new Set(['b', 'cite', 'code', 'del', 'dfn', 'em', 'i', 'ins', 'kbd', 'mark', 'q', 's', 'samp', 'small', 'strong', 'sub', 'sup', 'u', 'var']);

    for (let index = 0; index < cards.length; index += 1) {
      const card = cards[index];
      const expected = expectedByOrder.get(index + 1);
      if (!expected) {
        addViolation('missing-declaration', index + 1);
        continue;
      }
      const content = card.querySelector('.condition-content');
      if (!content) {
        addViolation('missing-content', expected.sourceId);
        continue;
      }

      if (card.dataset.sourceId !== expected.sourceId || card.dataset.sourceLocation !== expected.location) {
        addViolation('card-source-mismatch', { index: index + 1, card: card.dataset.sourceId, expected: expected.sourceId });
        mismatchedEntries += 1;
      }
      const markerNodes = Array.from(card.querySelectorAll('.metric-source'));
      if (markerNodes.length !== 2 || markerNodes.some((node) => node.dataset.sourceId !== expected.sourceId || node.dataset.sourceLocation !== expected.location)) {
        missingSourceMarkers += 1;
        addViolation('metric-source-marker', { index: index + 1, sourceId: expected.sourceId });
      }

      const text = content.textContent ?? '';
      for (const needle of expected.textContains ?? []) {
        if (!text.includes(needle)) {
          addViolation('missing-text', { index: index + 1, sourceId: expected.sourceId, needle: String(needle).slice(0, 100) });
          mismatchedEntries += 1;
        }
      }

      for (const required of expected.requiredAttributes ?? []) {
        const element = content.querySelector(required.tag);
        if (!element || element.getAttribute(required.name) !== required.value) {
          addViolation('required-attribute', { index: index + 1, required });
          mismatchedEntries += 1;
        }
      }

      const section = content.querySelector('section.condition-sheet');
      if (section) {
        if (section.getAttribute('data-source-id') !== expected.sourceId) {
          addViolation('inline-source-id', { index: index + 1, sourceId: expected.sourceId });
        }
        if (section.getAttribute('data-location') !== expected.location) {
          addViolation('inline-source-location', { index: index + 1, sourceId: expected.sourceId });
        }
      }

      if (expected.empty) {
        emptyCount += 1;
        if (content.childNodes.length !== 0) {
          addViolation('empty-content-not-empty', { index: index + 1, childNodes: content.childNodes.length });
          mismatchedEntries += 1;
        }
      }
      if (expected.singleText) {
        singleTextCount += 1;
        if (content.childNodes.length !== 1 || content.firstChild?.nodeType !== Node.TEXT_NODE) {
          addViolation('single-text-shape', { index: index + 1, childNodes: content.childNodes.length });
          mismatchedEntries += 1;
        }
      }

      const counts = {
        lists: content.querySelectorAll('ul, ol').length,
        listItems: content.querySelectorAll('li').length,
        tables: content.querySelectorAll('table').length,
        tableCells: content.querySelectorAll('td, th').length,
        emphasis: Array.from(content.querySelectorAll('*')).filter((element) => emphasis.has(element.localName)).length,
      };
      for (const key of Object.keys(structureTotals)) structureTotals[key] += counts[key];
      for (const [key, minimum] of Object.entries(expected.minimum ?? {})) {
        if (counts[key] < minimum) {
          addViolation('structure-below-declaration', { index: index + 1, key, actual: counts[key], minimum });
          mismatchedEntries += 1;
        }
      }

      if (expected.duplicateAttributes) {
        const duplicate = content.querySelector('.duplicate-attributes span');
        if (!duplicate) {
          duplicateAttributeFailures += 1;
          addViolation('duplicate-attribute-element-missing', index + 1);
        } else {
          for (const [name, value] of Object.entries(expected.duplicateAttributes)) {
            if (duplicate.getAttribute(name) !== value) {
              duplicateAttributeFailures += 1;
              addViolation('duplicate-attribute-value', { index: index + 1, name, actual: duplicate.getAttribute(name), expected: value });
            }
          }
        }
      }

      for (const node of Array.from(content.querySelectorAll('*'))) {
        const tag = node.localName.toLowerCase();
        if (tag === 'script' || tag === 'style' || tag === 'iframe' || tag === 'object' || tag === 'embed' || tag === 'link' || tag === 'meta' || tag === 'base' || tag === 'svg') {
          forbiddenElements += 1;
          addViolation('forbidden-element', { index: index + 1, tag });
        }
        for (const attribute of Array.from(node.attributes)) {
          if (attribute.name.toLowerCase().startsWith('on') || attribute.name.toLowerCase() === 'style') {
            eventAttributes += 1;
            addViolation('forbidden-attribute', { index: index + 1, tag, name: attribute.name });
          }
          if (attribute.name === 'href' || attribute.name === 'src') {
            let allowed = false;
            try {
              const url = new URL(attribute.value, document.baseURI);
              allowed = url.protocol === 'http:' || url.protocol === 'https:';
              if (allowed) {
                if (url.origin === location.origin && tag === 'img' && /\/media\/[^/]+\.(?:avif|gif|jpe?g|png|svg|webp)$/i.test(url.pathname)) allowed = true;
                else allowed = normalizedHosts.has(url.host.toLowerCase()) || (url.port === '' && normalizedHosts.has(url.hostname.toLowerCase()));
              }
            } catch {
              allowed = false;
            }
            if (!allowed) {
              unsafeUrlAttributes += 1;
              addViolation('unsafe-url-attribute', { index: index + 1, tag, name: attribute.name, value: attribute.value.slice(0, 200) });
            }
          }
        }
      }

      const instruction = card.querySelector('.instruction');
      if (instruction) offsets.push(Number((instruction.getBoundingClientRect().top - card.getBoundingClientRect().top).toFixed(2)));
    }

    const minOffset = offsets.length ? Math.min(...offsets) : null;
    const maxOffset = offsets.length ? Math.max(...offsets) : null;
    const runtime = window.__DASHBOARD_METRICS__ ?? null;
    return {
      viewport: viewportSize,
      cardCount: cards.length,
      emptyCount,
      singleTextCount,
      mismatchedEntries,
      missingSourceMarkers,
      duplicateAttributeFailures,
      eventAttributes,
      unsafeUrlAttributes,
      forbiddenElements,
      structureTotals,
      violations,
      instructionOffset: { min: minOffset, max: maxOffset, deviation: minOffset === null || maxOffset === null ? null : Number((maxOffset - minOffset).toFixed(2)) },
      runtime,
      timing: window.__DASHBOARD_TIMING__ ?? null,
      frameTiming: window.__DASHBOARD_FRAME_TIMING__ ?? null,
      execution: {
        eventRuns: Number(window.__conditionEventRuns ?? 0),
        dialogs: Number(window.__conditionDialogs ?? 0),
        errors: Number(window.__conditionErrors ?? 0),
        cspViolations: Number(window.__cspViolations ?? 0),
        layoutShift: Number(window.__layoutShift ?? 0),
      },
      title: document.title,
      htmlReady: document.documentElement.dataset.ready === 'true',
      jsHeapBytes: null,
      layoutMode: document.documentElement.dataset.layoutMode ?? null,
    };
  }, {
    expectedEntries: expected,
    imageHosts: hostAllowlist.imageHosts ?? [],
    linkHosts: hostAllowlist.linkHosts ?? [],
    viewportSize: viewport,
  });

  result.jsHeapBytes = metricMap.get('JSHeapUsedSize') ?? null;
  result.jsHeapMiB = result.jsHeapBytes === null ? null : Number((result.jsHeapBytes / 1024 / 1024).toFixed(2));
  result.domNodes = metricMap.get('Nodes') ?? null;
  result.jsEventListeners = metricMap.get('JSEventListeners') ?? null;
  result.navigationTiming = navigationTiming;
  result.ttiMs = ttiMs;
  const browseLayout = await page.evaluate(async () => {
    const before = Number(window.__layoutShift ?? 0);
    const cards = Array.from(document.querySelectorAll('.condition-card'));
    for (let index = 12; index < cards.length; index += 8) {
      cards[index]?.scrollIntoView({ block: 'start', behavior: 'auto' });
      await new Promise((resolve) => requestAnimationFrame(() => resolve(undefined)));
    }
    window.scrollTo(0, 0);
    await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(() => resolve(undefined))));
    return {
      before,
      after: Number(window.__layoutShift ?? 0),
      delta: Number((Number(window.__layoutShift ?? 0) - before).toFixed(5)),
      layoutSteady: document.documentElement.dataset.layoutSteady === 'true',
    };
  });
  result.browseLayout = browseLayout;
  return result;
}

async function main() {
  await mkdir(REPORT_DIR, { recursive: true });
  const expected = JSON.parse(await readFile(path.join(ROOT, 'data', 'expected-corpus.json'), 'utf8'));
  const hostAllowlist = JSON.parse(await readFile(path.join(ROOT, 'public', 'data', 'host-allowlist.json'), 'utf8'));
  const releaseAudit = JSON.parse(await readFile(path.join(ROOT, 'reports', 'release-audit.json'), 'utf8'));
  const allowedHosts = allowedHostNames([...(hostAllowlist.imageHosts ?? []), ...(hostAllowlist.linkHosts ?? [])]);

  const server = await startStaticServer({ port: 0 });
  const address = server.address();
  const port = typeof address === 'object' && address ? address.port : 4173;
  const origin = `http://127.0.0.1:${port}`;
  const { browser, executable } = await launchBrowser();
  const viewportResults = [];
  const requestLog = [];

  try {
    for (const viewport of VIEWPORTS) {
      const context = await browser.newContext({ viewport, locale: 'zh-CN', deviceScaleFactor: 1 });
      const page = await context.newPage();
      page.setDefaultTimeout(60000);
      const disallowedRequests = [];
      const externalRequests = [];
      const dialogs = [];
      const pageErrors = [];
      const consoleErrors = [];

      await page.addInitScript(() => {
        window.__conditionEventRuns = 0;
        window.__conditionDialogs = 0;
        window.__conditionErrors = 0;
        window.__cspViolations = 0;
        window.__layoutShift = 0;
        window.alert = () => { window.__conditionDialogs += 1; };
        window.confirm = () => { window.__conditionDialogs += 1; return false; };
        window.prompt = () => { window.__conditionDialogs += 1; return null; };
        window.addEventListener('error', () => { window.__conditionErrors += 1; });
        document.addEventListener('securitypolicyviolation', () => { window.__cspViolations += 1; });
        try {
          new PerformanceObserver((list) => {
            for (const entry of list.getEntries()) {
              if (!entry.hadRecentInput) window.__layoutShift += entry.value;
            }
          }).observe({ type: 'layout-shift', buffered: true });
        } catch {
          // Older browsers may not expose layout-shift entries.
        }
      });

      page.on('dialog', async (dialog) => {
        dialogs.push({ type: dialog.type(), message: dialog.message() });
        await dialog.dismiss().catch(() => undefined);
      });
      page.on('pageerror', (error) => pageErrors.push(error.message));
      page.on('console', (message) => {
        if (message.type() === 'error') consoleErrors.push(message.text());
      });
      page.on('request', (request) => {
        const url = new URL(request.url());
        if (url.origin === origin) return;
        externalRequests.push({ url: url.href, resourceType: request.resourceType() });
        if (!requestHostAllowed(url, origin, allowedHosts)) disallowedRequests.push(url.href);
      });

      await page.goto(`${origin}/`, { waitUntil: 'domcontentloaded' });
      const inspected = await inspectPage(page, expected.entries, hostAllowlist, viewport);
      await page.screenshot({ path: path.join(REPORT_DIR, `board-${viewport.width}x${viewport.height}.png`), fullPage: false });

      const layoutShift = Number((await page.evaluate(() => Number(window.__layoutShift ?? 0))).toFixed(5));
      const eventRuns = Number(await page.evaluate(() => Number(window.__conditionEventRuns ?? 0)));
      const cspViolations = Number(await page.evaluate(() => Number(window.__cspViolations ?? 0)));
      const result = {
        ...inspected,
        eventRuns,
        cspViolations,
        externalRequests,
        disallowedRequests,
        dialogs,
        pageErrors,
        consoleErrors,
        layoutShift,
      };
      viewportResults.push(result);
      requestLog.push({ viewport, requests: externalRequests });
      await context.close();
    }
  } finally {
    await browser.close();
    await new Promise((resolve) => server.close(resolve));
  }

  const offsetDeviations = viewportResults.map((result) => result.instructionOffset.deviation ?? 0);
  const crossViewportOffset = Math.max(...offsetDeviations) - Math.min(...offsetDeviations);
  const expectedCount = expected.entries.length;
  const checks = {
    allCardsRendered: viewportResults.every((result) => result.cardCount === expectedCount),
    allSourceMarkersPresent: viewportResults.every((result) => result.missingSourceMarkers === 0 && result.runtime?.uniqueSourceCount === expected.entries.length),
    declarationsMatched: viewportResults.every((result) => result.mismatchedEntries === 0),
    duplicateAttributesMatched: viewportResults.every((result) => result.duplicateAttributeFailures === 0),
    noScriptExecution: viewportResults.every((result) => result.eventRuns === 0 && result.execution.dialogs === 0 && result.dialogs.length === 0),
    noForbiddenDom: viewportResults.every((result) => result.eventAttributes === 0 && result.forbiddenElements === 0 && result.unsafeUrlAttributes === 0),
    noDisallowedRequests: viewportResults.every((result) => result.disallowedRequests.length === 0),
    noPageErrors: viewportResults.every((result) => result.pageErrors.length === 0),
    noCspViolations: viewportResults.every((result) => result.cspViolations === 0 && result.execution.cspViolations === 0),
    ttiWithinBudget: viewportResults.every((result) => result.ttiMs <= MAX_TTI_MS),
    memoryWithinBudget: viewportResults.every((result) => result.jsHeapMiB === null || result.jsHeapMiB <= MAX_MEMORY_MIB),
    layoutStable: viewportResults.every((result) => result.layoutShift <= MAX_CLS && result.browseLayout.delta <= MAX_CLS),
    instructionOffsetsWithin2px: viewportResults.every((result) => (result.instructionOffset.deviation ?? 0) <= MAX_POSITION_DEVIATION_PX),
    crossViewportOffsetWithin2px: crossViewportOffset <= MAX_POSITION_DEVIATION_PX,
    htmlReadyInBoth: viewportResults.every((result) => result.htmlReady && result.runtime?.productionReady === true),
    bundleBudget: releaseAudit.checks.scriptStyleRawUnder180KiB && releaseAudit.checks.scriptStyleGzipUnder260KiB,
  };
  const passed = Object.values(checks).every(Boolean);
  const report = {
    generatedAt: new Date().toISOString(),
    passed,
    chromium: executable,
    expectedCount,
    checks,
    budgets: {
      maxTtiMs: MAX_TTI_MS,
      maxMemoryMiB: MAX_MEMORY_MIB,
      maxCls: MAX_CLS,
      maxPositionDeviationPx: MAX_POSITION_DEVIATION_PX,
      relativeOffsetAcrossViewportsPx: Number(crossViewportOffset.toFixed(2)),
    },
    releaseBudget: releaseAudit.totals,
    viewports: viewportResults,
    requestLog,
  };
  await writeFile(path.join(REPORT_DIR, 'browser-verification.json'), `${JSON.stringify(report, null, 2)}\n`, 'utf8');
  console.log(JSON.stringify({ passed, checks, viewports: viewportResults.map((result) => ({
    viewport: result.viewport,
    cards: result.cardCount,
    ttiMs: result.ttiMs,
    heapMiB: result.jsHeapMiB,
    cls: result.layoutShift,
    offsetDeviation: result.instructionOffset.deviation,
    externalRequests: result.externalRequests.length,
    disallowedRequests: result.disallowedRequests.length,
    eventRuns: result.eventRuns,
    mismatches: result.mismatchedEntries,
  })) }, null, 2));
  if (!passed) process.exitCode = 1;
}

main().catch((error) => {
  console.error(error instanceof Error ? error.stack ?? error.message : error);
  process.exitCode = 1;
});
