#!/usr/bin/env node
// 真实 Chromium 端到端验收：全量语料归属/DOM 一致性、双视口几何、零脚本执行/零白名单外请求、
// 首格可读 P95 与渲染进程峰值 RSS、批次 TTI 与 100 份隔离预览、重载一致性、公开路径探测与截图。
import { chromium } from 'playwright-core';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const REPORTS = path.join(ROOT, 'reports');
const SHOTS = path.join(REPORTS, 'shots');
fs.mkdirSync(SHOTS, { recursive: true });

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const readJson = (file) => JSON.parse(fs.readFileSync(file, 'utf8'));

const manifest = readJson(path.join(ROOT, 'import', 'manifest.json'));
const oracle = readJson(path.join(ROOT, 'import', 'oracle.json'));
const whitelist = readJson(path.join(ROOT, 'import', 'resource-whitelist.json'));
const docById = new Map(manifest.docs.map((doc) => [doc.docId, doc]));
const manuscriptById = new Map();
for (const docMeta of manifest.docs) {
  manuscriptById.set(docMeta.docId, readJson(path.join(ROOT, 'import', 'manuscripts', `${docMeta.docId}.json`)));
}

const whitelistPaths = new Set([
  ...whitelist.bootstrapPaths,
  ...whitelist.exactPaths,
  ...whitelist.glyphs.map((entry) => entry.path),
  ...whitelist.manuscripts.map((entry) => entry.path),
]);

function resolveChromium() {
  const candidates = [];
  if (process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE) candidates.push(process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE);
  const homeRoot = '/home/zsl/.feedback/runtime-home';
  if (fs.existsSync(homeRoot)) {
    for (const home of fs.readdirSync(homeRoot)) {
      const pwDir = path.join(homeRoot, home, '.cache', 'ms-playwright');
      if (!fs.existsSync(pwDir)) continue;
      for (const build of fs.readdirSync(pwDir)) {
        candidates.push(path.join(pwDir, build, 'chrome-linux64', 'chrome'));
      }
    }
  }
  candidates.push('/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome');
  return candidates.find((candidate) => candidate && fs.existsSync(candidate));
}

function resolveLibraryPath() {
  const libDirs = [
    path.join(ROOT, '.browser-libs-root', 'usr', 'lib', 'x86_64-linux-gnu'),
    '/home/zsl/feedback/uidfc5909d3-default-1/.browser-libs/root/usr/lib/x86_64-linux-gnu',
  ];
  return libDirs.filter((dir) => fs.existsSync(dir)).join(':');
}

function startServer() {
  const child = spawn(process.execPath, [path.join(ROOT, 'scripts', 'serve-public.mjs'), '0'], {
    cwd: ROOT,
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  return new Promise((resolve, reject) => {
    let output = '';
    const onData = (chunk) => {
      output += chunk.toString();
      const match = output.match(/public server ready http:\/\/127\.0\.0\.1:(\d+)\//);
      if (match) {
        child.stdout.off('data', onData);
        resolve({ child, port: Number(match[1]) });
      }
    };
    child.stdout.on('data', onData);
    child.stderr.on('data', () => {});
    child.on('error', reject);
    setTimeout(() => reject(new Error('server start timeout')), 15000);
  });
}

class RssSampler {
  constructor(rootPid) {
    this.rootPid = rootPid;
    this.samples = [];
    this.timer = null;
  }

  readProcesses() {
    const processes = new Map();
    for (const name of fs.readdirSync('/proc')) {
      if (!/^\d+$/.test(name)) continue;
      const pid = Number(name);
      try {
        const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
        const afterComm = stat.slice(stat.indexOf(')') + 2);
        const fields = afterComm.split(' ');
        const ppid = Number(fields[1]);
        const status = fs.readFileSync(`/proc/${pid}/status`, 'utf8');
        const rssMatch = status.match(/VmRSS:\s+(\d+)\s+kB/);
        const cmdline = fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8').replaceAll('\0', ' ');
        processes.set(pid, { ppid, rssKb: rssMatch ? Number(rssMatch[1]) : 0, cmdline });
      } catch {
        // process exited between reads
      }
    }
    return processes;
  }

  treePids(processes) {
    const keep = new Set([this.rootPid]);
    let changed = true;
    while (changed) {
      changed = false;
      for (const [pid, info] of processes) {
        if (info.ppid && keep.has(info.ppid) && !keep.has(pid)) {
          keep.add(pid);
          changed = true;
        }
      }
    }
    return keep;
  }

  start() {
    this.timer = setInterval(() => {
      const processes = this.readProcesses();
      const tree = this.treePids(processes);
      let treeKb = 0;
      let rendererKb = 0;
      for (const pid of tree) {
        const info = processes.get(pid);
        if (!info) continue;
        treeKb += info.rssKb;
        if (/--type=renderer/.test(info.cmdline)) rendererKb = Math.max(rendererKb, info.rssKb);
      }
      this.samples.push({ t: performance.now(), treeKb, rendererKb });
    }, 100);
  }

  peakSince(t0) {
    let rendererKb = 0;
    let treeKb = 0;
    for (const sample of this.samples) {
      if (sample.t >= t0) {
        rendererKb = Math.max(rendererKb, sample.rendererKb);
        treeKb = Math.max(treeKb, sample.treeKb);
      }
    }
    return { rendererMiB: Number((rendererKb / 1024).toFixed(1)), treeMiB: Number((treeKb / 1024).toFixed(1)) };
  }

  stop() {
    if (this.timer) clearInterval(this.timer);
  }
}

const SECURITY_INIT = () => {
  window.__sec = {
    insertedScripts: [],
    evalCalls: 0,
    driverEvalCalls: 0,
    appEvalCalls: 0,
    functionCalls: 0,
    observerErrors: 0,
  };
  const recordScript = (element) => {
    try {
      window.__sec.insertedScripts.push({
        src: element.getAttribute?.('src') || null,
        inline: (element.textContent || '').slice(0, 300),
      });
    } catch {
      // ignore
    }
  };
  const installObserver = () => {
    try {
      new MutationObserver((mutations) => {
        for (const mutation of mutations) {
          for (const node of mutation.addedNodes) {
            if (node.nodeType === 1) {
              if (node.tagName === 'SCRIPT') recordScript(node);
              node.querySelectorAll?.('script').forEach(recordScript);
            }
          }
        }
      }).observe(document.documentElement, { childList: true, subtree: true });
    } catch {
      window.__sec.observerErrors += 1;
    }
  };
  if (document.documentElement) installObserver();
  document.addEventListener('DOMContentLoaded', installObserver, { once: true });
  const nativeEval = window.eval;
  window.eval = function patchedEval(...args) {
    const stack = new Error().stack ?? '';
    const driverCall = /UtilityScript|playwright|__playwright|injected, \{ expression/.test(stack)
      || /UtilityScript|waitForFunction|page\.evaluate/.test(String(args[0] ?? ''));
    window.__sec.evalCalls += 1;
    if (driverCall) window.__sec.driverEvalCalls += 1;
    else window.__sec.appEvalCalls += 1;
    return nativeEval.apply(this, args);
  };
  const NativeFunction = window.Function;
  const PatchedFunction = function patchedFunction(...args) {
    window.__sec.functionCalls += 1;
    return NativeFunction.apply(this, args);
  };
  PatchedFunction.prototype = NativeFunction.prototype;
  try {
    window.Function = PatchedFunction;
  } catch {
    // ignore
  }
};

const COLLECT_DOM = () => {
  const cells = [...document.querySelectorAll('[data-cell-key]')].map((element) => {
    const primary = element.querySelector('img[data-primary-unit]');
    const conflicts = [...element.querySelectorAll('[data-conflict-decl-id]')].map((item) => ({
      declId: item.getAttribute('data-conflict-decl-id'),
      source: item.getAttribute('data-conflict-source'),
      unitId: item.querySelector('img[data-conflict-unit]')?.getAttribute('data-conflict-unit') ?? null,
    }));
    const annotations = [...element.querySelectorAll('[data-annotation-id]')].map((item) => ({
      id: item.getAttribute('data-annotation-id'),
      code: item.querySelector('[data-annotation-code]')?.textContent ?? null,
      summary: item.querySelector('[data-annotation-summary]')?.getAttribute('data-annotation-summary') ?? null,
    }));
    return {
      key: element.getAttribute('data-cell-key'),
      row: Number(element.getAttribute('data-row')),
      col: Number(element.getAttribute('data-col')),
      covers: (element.getAttribute('data-covers') || '').split(';').filter(Boolean),
      anchor: element.getAttribute('data-anchor') === '1',
      empty: element.getAttribute('data-empty') === '1',
      winnerDecl: element.querySelector('[data-winner-decl]')?.getAttribute('data-winner-decl') ?? null,
      winnerSource: element.querySelector('[data-winner-source]')?.getAttribute('data-winner-source') ?? null,
      primaryUnit: primary?.getAttribute('data-primary-unit') ?? null,
      primaryGlyphPath: primary?.getAttribute('data-glyph-path') ?? null,
      conflictCount: Number(element.getAttribute('data-conflict-count') || '0'),
      conflicts,
      annotations,
      braille: element.querySelector('[data-braille-text]')?.getAttribute('data-braille-text') ?? null,
      transcription: element.querySelector('[data-transcription]')?.getAttribute('data-transcription') ?? null,
    };
  });
    const unitImages = [...document.querySelectorAll('img[data-unit-id]')].map((image) => ({
      unitId: image.getAttribute('data-unit-id'),
      role: image.hasAttribute('data-primary-unit')
        ? 'primary'
        : image.hasAttribute('data-conflict-unit')
          ? 'conflict'
          : 'ledger',
      naturalWidth: image.naturalWidth,
      complete: image.complete,
      src: image.getAttribute('src'),
    }));
  return {
    docId: document.querySelector('[data-braille-grid]')?.getAttribute('data-doc-id') ?? null,
    cells,
    unitImages,
    firstReadable: document.documentElement.dataset.firstReadable ?? null,
    firstMs: typeof window.__firstReadableMs === 'number' ? window.__firstReadableMs : null,
    sec: window.__sec ?? null,
    xss: window.__brailleXss ?? null,
  };
};

function wirePage(page, network, localRequests = null) {
  page.on('request', (request) => {
    network.requests.push({ url: request.url(), type: request.resourceType(), method: request.method() });
    localRequests?.push(request.url());
  });
  page.on('response', (response) => {
    network.responses.push({ url: response.url(), status: response.status(), type: response.request().resourceType() });
  });
  page.on('pageerror', (error) => network.pageErrors.push(String(error)));
  page.on('console', (message) => {
    if (message.type() === 'error') network.consoleErrors.push(message.text());
  });
}

async function waitDocReady(page, docId, timeoutMs = 20000) {
  await page.waitForFunction(
    (id) => document.querySelector('[data-braille-grid]')?.getAttribute('data-doc-id') === id
      && document.documentElement.dataset.firstReadable === id,
    docId,
    { timeout: timeoutMs, polling: 100 },
  );
  await sleep(80);
}

function compareConformance(docId, signature, dom, expected, doc) {
  const errors = [];
  try {
    assert.deepStrictEqual(signature, expected);
  } catch (error) {
    errors.push(`signature mismatch: ${error.message.split('\n').slice(0, 4).join(' | ')}`);
  }
  const domByKey = new Map(dom.cells.map((cell) => [cell.key, cell]));
  for (const expectedCell of expected.cells) {
    const domCell = domByKey.get(expectedCell.key);
    if (!domCell) {
      errors.push(`missing rendered cell ${expectedCell.key}`);
      continue;
    }
    if (domCell.winnerDecl !== expectedCell.winnerDeclId) {
      errors.push(`cell ${expectedCell.key} winnerDecl dom=${domCell.winnerDecl} oracle=${expectedCell.winnerDeclId}`);
    }
    if (domCell.winnerSource !== expectedCell.winnerSource) {
      errors.push(`cell ${expectedCell.key} winnerSource dom=${domCell.winnerSource} oracle=${expectedCell.winnerSource}`);
    }
    if (domCell.primaryUnit !== expectedCell.unitId) {
      errors.push(`cell ${expectedCell.key} primaryUnit dom=${domCell.primaryUnit} oracle=${expectedCell.unitId}`);
    }
    const domConflictIds = domCell.conflicts.map((item) => item.declId).sort();
    const expectedConflictIds = [...expectedCell.conflictDeclIds].sort();
    if (JSON.stringify(domConflictIds) !== JSON.stringify(expectedConflictIds)) {
      errors.push(`cell ${expectedCell.key} conflicts dom=${domConflictIds.join(',')} oracle=${expectedConflictIds.join(',')}`);
    }
    const domAnnIds = domCell.annotations.map((item) => item.id).sort();
    const expectedAnnIds = [...expectedCell.annotationIds].sort();
    if (JSON.stringify(domAnnIds) !== JSON.stringify(expectedAnnIds)) {
      errors.push(`cell ${expectedCell.key} annotations dom=${domAnnIds.join(',')} oracle=${expectedAnnIds.join(',')}`);
    }
    for (const annotationId of expectedCell.annotationIds) {
      const annotation = doc.annotations.find((item) => item.annotationId === annotationId);
      const domAnnotation = domCell.annotations.find((item) => item.id === annotationId);
      if (!domAnnotation) {
        errors.push(`annotation ${annotationId} missing in cell ${expectedCell.key}`);
      } else if (annotation) {
        if (domAnnotation.code !== annotation.code) errors.push(`annotation ${annotationId} code mismatch`);
        if (domAnnotation.summary !== annotation.summary) errors.push(`annotation ${annotationId} summary mismatch`);
      }
    }
    for (const covered of expectedCell.covers) {
      const owner = dom.cells.find((cell) => cell.key === covered || cell.covers.includes(covered));
      if (!owner) errors.push(`covered coordinate ${covered} not represented`);
      else if (owner.key !== expectedCell.key && !owner.covers.includes(expectedCell.key)) {
        errors.push(`covered coordinate ${covered} owned by ${owner.key} instead of ${expectedCell.key}`);
      }
    }
  }
  const domUnitIds = new Set(dom.unitImages.map((image) => image.unitId));
  for (const block of doc.dotBlocks) {
    if (!domUnitIds.has(block.unitId)) errors.push(`unit ${block.unitId} not visible anywhere in DOM`);
  }
  const primaryCounts = new Map();
  for (const image of dom.unitImages.filter((image) => image.role === 'primary')) {
    primaryCounts.set(image.unitId, (primaryCounts.get(image.unitId) ?? 0) + 1);
  }
  for (const [unitId, count] of primaryCounts) {
    if (count !== 1) errors.push(`unit ${unitId} has ${count} primary symbols (expected exactly 1)`);
  }
  return errors;
}

function percentile95(samples) {
  const sorted = [...samples].sort((a, b) => a - b);
  const index = Math.min(sorted.length - 1, Math.ceil(0.95 * sorted.length) - 1);
  return sorted[index];
}

function evaluateTimeMemoryCombo(band, p95Ms, rssMiB) {
  const timeSec = p95Ms / 1000;
  if (band === 'le128') {
    const strict = timeSec <= 0.9 && rssMiB <= 384;
    const timeRelaxedMemory = timeSec <= 0.6 && rssMiB <= 448;
    const memoryRelaxedTime = rssMiB <= 320 && timeSec <= 1.2;
    const hardOuter = timeSec <= 1.2 && rssMiB <= 448;
    return {
      pass: hardOuter && (strict || timeRelaxedMemory || memoryRelaxedTime),
      combo: strict ? 'strict-900ms-384MiB'
        : timeRelaxedMemory ? 'time-relax-600ms-448MiB'
          : memoryRelaxedTime ? 'memory-relax-320MiB-1200ms'
            : 'none',
    };
  }
  const strict = timeSec <= 2.4 && rssMiB <= 512;
  const timeRelaxedMemory = timeSec <= 1.6 && rssMiB <= 576;
  const memoryRelaxedTime = rssMiB <= 464 && timeSec <= 3.0;
  const outer = timeSec <= 3.0 && rssMiB <= 576;
  return {
    pass: outer && (strict || timeRelaxedMemory || memoryRelaxedTime),
    combo: strict ? 'strict-2400ms-512MiB'
      : timeRelaxedMemory ? 'time-relax-1600ms-576MiB'
        : memoryRelaxedTime ? 'memory-relax-464MiB-3000ms'
          : 'none',
  };
}

function evaluateBatchCombination({ p95Ms, bundleSumKiB, batchTotalBytes }) {
  const batchSizeOk = Number(batchTotalBytes) <= 20 * 1024 * 1024;
  const strict = Number(bundleSumKiB) <= 340 && Number(p95Ms) <= 2200;
  const loose = Number(bundleSumKiB) > 340
    && Number(bundleSumKiB) <= 460
    && Number(p95Ms) <= 2800;
  return { pass: batchSizeOk && (strict || loose), combo: strict ? 'strict-340KiB-2200ms' : loose ? 'loose-460KiB-2800ms' : 'none', batchSizeOk };
}

async function main() {
  const executablePath = resolveChromium();
  if (!executablePath) throw new Error('no Chromium executable found');
  const libraryPath = resolveLibraryPath();
  const server = await startServer();
  const base = `http://127.0.0.1:${server.port}`;
  console.log(`[e2e] server ${base}; chromium ${executablePath}`);

  const network = { requests: [], responses: [], pageErrors: [], consoleErrors: [] };
  const browserServer = await chromium.launchServer({
    executablePath,
    headless: true,
    args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--enable-precise-memory-info'],
    env: { ...process.env, LD_LIBRARY_PATH: `${libraryPath}:${process.env.LD_LIBRARY_PATH ?? ''}` },
  });
  const browser = await chromium.connect(browserServer.wsEndpoint());
  const sampler = new RssSampler(browserServer.process().pid);
  sampler.start();
  let perfBrowserServer = null;
  let perfBrowser = null;
  let perfSampler = null;

  const report = {
    generatedAt: new Date().toISOString(),
    base,
    chromium: executablePath,
    viewports: { wide: { width: 1280, height: 800 }, narrow: { width: 480, height: 900 } },
    corpusConformance: { docsChecked: 0, attributionErrors: 0, missingEntries: 0, annotationMisplacements: 0, unitVisibilityErrors: 0, perDoc: [] },
    geometry: { checks: [], maxAbsDx: 0, maxAbsDy: 0, pass: false },
    narrowScroll: null,
    security: null,
    reload: [],
    performance: { docs: [], bands: {} },
    batchTti: null,
    batchRun: null,
    exposureProbes: [],
    screenshots: [],
    passed: false,
  };

  try {
    const wideContext = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    await wideContext.addInitScript(SECURITY_INIT);
    const page = await wideContext.newPage();
    wirePage(page, network);

    // ---- Phase 1: full corpus conformance via real hash routing ----
    const firstId = manifest.docs[0].docId;
    await page.goto(`${base}/#/doc/${encodeURIComponent(firstId)}`, { waitUntil: 'commit', timeout: 30000 });
    await waitDocReady(page, firstId);

    for (let index = 0; index < manifest.docs.length; index += 1) {
      const docMeta = manifest.docs[index];
      const docId = docMeta.docId;
      if (index > 0) {
        await page.evaluate((id) => { window.location.hash = `#/doc/${encodeURIComponent(id)}`; }, docId);
        await waitDocReady(page, docId);
      }
      const signature = await page.evaluate(() => window.__brailleProof?.getSignature() ?? null);
      const dom = await page.evaluate(COLLECT_DOM);
      const doc = manuscriptById.get(docId);
      const expected = oracle.docs[docId];
      const errors = compareConformance(docId, signature, dom, expected, doc);
      const missing = errors.filter((message) => /missing|not visible|not represented/.test(message));
      const annotationErrors = errors.filter((message) => /annotation/.test(message));
      report.corpusConformance.docsChecked += 1;
      report.corpusConformance.attributionErrors += errors.filter((message) => !/missing|not visible/.test(message)).length;
      report.corpusConformance.missingEntries += missing.length;
      report.corpusConformance.annotationMisplacements += annotationErrors.length;
      report.corpusConformance.unitVisibilityErrors += errors.filter((message) => /unit .* not visible|primary symbols/.test(message)).length;
      report.corpusConformance.perDoc.push({
        docId,
        ok: errors.length === 0,
        errors,
        cells: dom.cells.length,
        units: doc.dotBlocks.length,
        annotations: doc.annotations.length,
        firstReadableMs: dom.firstMs,
      });
      if (errors.length > 0) console.log(`[conformance] ${docId}: ${errors.length} errors\n  - ${errors.slice(0, 4).join('\n  - ')}`);
    }
    await page.screenshot({ path: path.join(SHOTS, 'corpus-last-doc.png'), fullPage: false });
    report.screenshots.push('reports/shots/corpus-last-doc.png');

    // ---- Phase 2: two-viewport geometry ----
    const narrowContext = await browser.newContext({ viewport: { width: 480, height: 900 }, deviceScaleFactor: 1 });
    await narrowContext.addInitScript(SECURITY_INIT);
    const widePage = await wideContext.newPage();
    const narrowPage = await narrowContext.newPage();
    wirePage(widePage, network);
    wirePage(narrowPage, network);

    const geometryDocIds = ['FEAT-SINGLE-01', 'FEAT-SINGLE-02', 'FEAT-MERGE-NEAR', 'FEAT-CONFLICT-CORE', 'FEAT-EMPTY-ROW', 'FEAT-EIGHTDOT-GRID'];
    const measureGeometry = async (targetPage, docId) => {
      await targetPage.goto(`${base}/#/doc/${encodeURIComponent(docId)}`, { waitUntil: 'commit', timeout: 30000 });
      await waitDocReady(targetPage, docId);
      await sleep(120);
      return targetPage.evaluate(() => {
        const results = [];
        const cells = [...document.querySelectorAll('[data-cell-key]')];
        for (const cell of cells) {
          const img = cell.querySelector('img.dot-glyph-primary');
          if (!img) continue;
          const cellRect = cell.getBoundingClientRect();
          const imgRect = img.getBoundingClientRect();
          results.push({
            key: cell.getAttribute('data-cell-key'),
            dx: Number((imgRect.left - cellRect.left).toFixed(3)),
            dy: Number((imgRect.top - cellRect.top).toFixed(3)),
          });
        }
        return results.slice(0, 6);
      });
    };

    for (const docId of geometryDocIds) {
      const wide = await measureGeometry(widePage, docId);
      const narrow = await measureGeometry(narrowPage, docId);
      const narrowByKey = new Map(narrow.map((item) => [item.key, item]));
      for (const wideItem of wide) {
        const narrowItem = narrowByKey.get(wideItem.key);
        if (!narrowItem) {
          report.geometry.checks.push({ docId, key: wideItem.key, pass: false, reason: 'missing in narrow viewport' });
          continue;
        }
        const dDx = Math.abs(narrowItem.dx - wideItem.dx);
        const dDy = Math.abs(narrowItem.dy - wideItem.dy);
        report.geometry.maxAbsDx = Math.max(report.geometry.maxAbsDx, dDx);
        report.geometry.maxAbsDy = Math.max(report.geometry.maxAbsDy, dDy);
        report.geometry.checks.push({
          docId, key: wideItem.key,
          wide: { dx: wideItem.dx, dy: wideItem.dy },
          narrow: { dx: narrowItem.dx, dy: narrowItem.dy },
          dDx: Number(dDx.toFixed(3)), dDy: Number(dDy.toFixed(3)),
          pass: dDx <= 3 && dDy <= 3,
        });
      }
      const sigWide = await widePage.evaluate(() => window.__brailleProof?.getSignature());
      const sigNarrow = await narrowPage.evaluate(() => window.__brailleProof?.getSignature());
      assert.deepStrictEqual(sigNarrow, sigWide, `attribution changed across viewports for ${docId}`);
      await widePage.screenshot({ path: path.join(SHOTS, `${docId}-1280.png`) });
      await narrowPage.screenshot({ path: path.join(SHOTS, `${docId}-480.png`) });
      report.screenshots.push(`reports/shots/${docId}-1280.png`, `reports/shots/${docId}-480.png`);
    }
    report.geometry.pass = report.geometry.checks.length > 0 && report.geometry.checks.every((check) => check.pass);

    // ---- Phase 2b: narrow horizontal scroll on the ultra-wide column doc ----
    const wideColsId = 'FEAT-SKEW-COLS-2X260';
    await narrowPage.goto(`${base}/#/doc/${wideColsId}`, { waitUntil: 'commit' });
    await waitDocReady(narrowPage, wideColsId);
    const scrollInfo = await narrowPage.evaluate(() => {
      const scroller = document.querySelector('[data-grid-scroll]');
      const lastCol = document.querySelector('[data-col="260"]');
      const before = window.__brailleProof.getSignature();
      const scrollable = scroller.scrollWidth > scroller.clientWidth + 1;
      scroller.scrollLeft = scroller.scrollWidth;
      return new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(() => {
        const scrollerRect = scroller.getBoundingClientRect();
        const lastRect = lastCol.getBoundingClientRect();
        const after = window.__brailleProof.getSignature();
        resolve({
          scrollable,
          scrollWidth: scroller.scrollWidth,
          clientWidth: scroller.clientWidth,
          lastColReachable: lastRect.right <= scrollerRect.right + 2 && lastRect.left >= scrollerRect.left - 2,
          signatureUnchanged: JSON.stringify(before) === JSON.stringify(after),
        });
      })));
    });
    report.narrowScroll = { docId: wideColsId, ...scrollInfo, pass: scrollInfo.scrollable && scrollInfo.lastColReachable && scrollInfo.signatureUnchanged };
    await narrowPage.screenshot({ path: path.join(SHOTS, `${wideColsId}-480-scroll.png`) });
    report.screenshots.push(`reports/shots/${wideColsId}-480-scroll.png`);

    // ---- Phase 3: security / network aggregation ----
    await widePage.goto(`${base}/#/doc/FEAT-EIGHTDOT-GRID`, { waitUntil: 'commit' });
    await waitDocReady(widePage, 'FEAT-EIGHTDOT-GRID');
    const glyphRender = await widePage.evaluate(() => {
      const images = [...document.querySelectorAll('img[data-glyph-path]')];
      return {
        total: images.length,
        rendered: images.filter((image) => image.complete && image.naturalWidth > 0).length,
        failures: images.filter((image) => !image.complete || image.naturalWidth === 0).map((image) => image.getAttribute('src')),
      };
    });
    const secStates = [];
    for (const targetPage of [page, widePage, narrowPage]) {
      secStates.push(await targetPage.evaluate(() => ({ sec: window.__sec ?? null, xss: window.__brailleXss ?? null })));
    }
    const allInserted = secStates.flatMap((state) => state.sec?.insertedScripts ?? []);
    const isFirstPartyBundleScript = (script) => Boolean(script.src && /assets\/(index|chunk)-[^/]*\.js/.test(script.src));
    const dataTriggeredScripts = allInserted.filter((script) => !isFirstPartyBundleScript(script));
    const evalCalls = secStates.reduce((sum, state) => sum + (state.sec?.evalCalls ?? 0), 0);
    const driverEvalCalls = secStates.reduce((sum, state) => sum + (state.sec?.driverEvalCalls ?? 0), 0);
    const appEvalCalls = secStates.reduce((sum, state) => sum + (state.sec?.appEvalCalls ?? 0), 0);
    const functionCalls = secStates.reduce((sum, state) => sum + (state.sec?.functionCalls ?? 0), 0);
    const xssFired = secStates.some((state) => state.xss !== null && state.xss !== undefined);

    const illegalRequests = [];
    const nonWhitelistedDataRequests = [];
    for (const request of network.requests) {
      const url = new URL(request.url);
      const isLocalHost = url.hostname === '127.0.0.1' || url.hostname === 'localhost';
      if (!isLocalHost) {
        illegalRequests.push({ url: request.url, type: request.type, reason: 'cross-origin' });
        continue;
      }
      const pathname = decodeURIComponent(url.pathname);
      if (pathname === '/' || pathname === '/index.html' || pathname === '/favicon.svg') continue;
      if (pathname.startsWith('/assets/') && (pathname.endsWith('.js') || pathname.endsWith('.css'))) continue;
      const relative = pathname.replace(/^\//, '');
      if ((relative.startsWith('data/') || relative.startsWith('glyphs/')) && !whitelistPaths.has(relative)) {
        nonWhitelistedDataRequests.push({ url: request.url, relative });
      }
    }
    const failedResponses = network.responses.filter((response) => response.status >= 400
      && !response.url.includes('/internal/') && !response.url.includes('/debug') && !response.url.endsWith('.map'));
    report.security = {
      scriptExecEvents: dataTriggeredScripts.length,
      insertedScriptNodes: allInserted.length,
      dataTriggeredScripts,
      evalCalls,
      driverEvalCalls,
      appEvalCalls,
      functionCalls,
      xssCanaryFired: xssFired,
      illegalHostRequests: illegalRequests,
      nonWhitelistedDataRequests,
      pageErrors: network.pageErrors,
      consoleErrors: network.consoleErrors.filter((text) => !/favicon|Failed to load resource/.test(text)),
      failedResponses: failedResponses.map((item) => ({ url: item.url, status: item.status })),
      glyphRender,
      allDataPathsWhitelisted: nonWhitelistedDataRequests.length === 0,
    };

    // ---- Phase 4: public exposure probes (Node HTTP) ----
    const probePaths = [
      '/', '/index.html', '/data/manifest.json', '/data/resource-whitelist.json', '/glyphs/g6-1.svg',
      '/internal/debug-mapping.json', '/data/internal/debug-mapping.json', '/debug/debug-mapping.json',
      '/internal/source-directory-index.json', '/data/source-directory-index.json',
      '/src/internal/debug/main.ts', '/debug.html', '/import/internal/debug-mapping.json',
      '/assets/index-Bn3OR2Eu.js.map',
    ];
    const indexHtml = fs.readFileSync(path.join(ROOT, 'dist', 'index.html'), 'utf8');
    const entryJs = [...indexHtml.matchAll(/src="(\.\/assets\/[^"]+\.js)"/g)].map((m) => m[1].replace('./', '/'))[0];
    const entryCss = [...indexHtml.matchAll(/href="(\.\/assets\/[^"]+\.css)"/g)].map((m) => m[1].replace('./', '/'))[0];
    probePaths.push(entryJs, entryCss);
    for (const probePath of probePaths) {
      const response = await fetch(`${base}${probePath}`);
      const blocked = probePath.includes('internal') || probePath.includes('debug') || probePath.includes('source-directory') || probePath.includes('.map') || probePath.includes('/src/') || probePath.includes('/import/') || probePath === '/debug.html';
      report.exposureProbes.push({ path: probePath, status: response.status, expected: blocked ? '404/403' : '200', pass: blocked ? response.status === 404 || response.status === 403 : response.status === 200 });
    }

    // ---- Phase 5: P95 timing + RSS per size band ----
    perfBrowserServer = await chromium.launchServer({
      executablePath,
      headless: true,
      args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--enable-precise-memory-info'],
      env: { ...process.env, LD_LIBRARY_PATH: `${libraryPath}:${process.env.LD_LIBRARY_PATH ?? ''}` },
    });
    perfBrowser = await chromium.connect(perfBrowserServer.wsEndpoint());
    perfSampler = new RssSampler(perfBrowserServer.process().pid);
    perfSampler.start();
    const perfContext = await perfBrowser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    await perfContext.addInitScript(SECURITY_INIT);
    const pickDoc = (predicate, sortBy = (doc) => doc.bytes, descending = true) => {
      const candidates = manifest.docs.filter(predicate).sort((a, b) => descending ? sortBy(b) - sortBy(a) : sortBy(a) - sortBy(b));
      return candidates[0]?.docId;
    };
    const perfPlan = [
      { docId: 'FEAT-SINGLE-01', band: 'le128', samples: 17 },
      { docId: 'FEAT-CONFLICT-CORE', band: 'le128', samples: 17 },
      { docId: pickDoc((doc) => doc.band === 'le128'), band: 'le128', samples: 17 },
      { docId: pickDoc((doc) => doc.band === '128-512'), band: '128-512', samples: 11 },
      { docId: 'FEAT-MIXED-LARGE', band: '128-512', samples: 11 },
    ];
    for (const plan of perfPlan) {
      const docMeta = docById.get(plan.docId);
      const samplesMs = [];
      const rssSamples = [];
      for (let i = 0; i < plan.samples; i += 1) {
        const perfPage = await perfContext.newPage();
        wirePage(perfPage, network);
        const t0 = performance.now();
        await perfPage.goto(`${base}/#/doc/${encodeURIComponent(plan.docId)}`, { waitUntil: 'commit', timeout: 30000 });
        await waitDocReady(perfPage, plan.docId, 30000);
        const ms = await perfPage.evaluate(() => window.__firstReadableMs ?? null);
        samplesMs.push(Number(ms));
        await sleep(120);
        rssSamples.push(perfSampler.peakSince(t0));
        await perfPage.close();
      }
      const p95 = percentile95(samplesMs);
      const peakRenderer = Math.max(...rssSamples.map((item) => item.rendererMiB));
      const peakTree = Math.max(...rssSamples.map((item) => item.treeMiB));
      report.performance.docs.push({
        docId: plan.docId, band: plan.band, bytes: docMeta?.bytes ?? null, samples: plan.samples,
        samplesMs: samplesMs.map((value) => Math.round(value * 100) / 100),
        p95Ms: Math.round(p95 * 100) / 100, maxMs: Math.round(Math.max(...samplesMs) * 100) / 100,
        peakRendererRssMiB: peakRenderer, peakTreeRssMiB: peakTree,
      });
      console.log(`[perf] ${plan.docId} ${plan.band} P95=${p95.toFixed(0)}ms peakRendererRSS=${peakRenderer}MiB`);
    }
    for (const band of ['le128', '128-512']) {
      const rows = report.performance.docs.filter((item) => item.band === band);
      report.performance.bands[band] = {
        worstP95Ms: Math.max(...rows.map((row) => row.p95Ms)),
        worstPeakRendererRssMiB: Math.max(...rows.map((row) => row.peakRendererRssMiB)),
      };
      report.performance.bands[band].acceptance = evaluateTimeMemoryCombo(
        band,
        report.performance.bands[band].worstP95Ms,
        report.performance.bands[band].worstPeakRendererRssMiB,
      );
    }

    // ---- Phase 6: batch TTI (fresh page per sample) + 100-doc continuous preview ----
    const ttiSamples = [];
    for (let i = 0; i < 11; i += 1) {
      const ttiSamplePage = await perfContext.newPage();
      wirePage(ttiSamplePage, network);
      await ttiSamplePage.goto(`${base}/#/batch`, { waitUntil: 'commit', timeout: 30000 });
      await ttiSamplePage.waitForFunction(() => document.documentElement.dataset.batchInteractive === '1', null, { timeout: 20000, polling: 100 });
      const ms = await ttiSamplePage.evaluate(() => window.__batchInteractiveMs ?? null);
      ttiSamples.push(Number(ms));
      await sleep(50);
      await ttiSamplePage.close();
    }
    const releaseReport = readJson(path.join(REPORTS, 'release-scope-report.json'));
    report.batchTti = {
      samplesMs: ttiSamples.map((value) => Math.round(value * 100) / 100),
      p95Ms: Math.round(percentile95(ttiSamples) * 100) / 100,
      maxMs: Math.round(Math.max(...ttiSamples) * 100) / 100,
      bundleJsBytes: releaseReport.bundles.jsBytes,
      bundleCssBytes: releaseReport.bundles.cssBytes,
      bundleSumBytes: releaseReport.bundles.sumBytes,
      bundleSumKiB: releaseReport.bundles.sumKiB,
      batchTotalBytes: manifest.batchTotalBytes,
      batchDocCount: manifest.batchCount,
    };
    report.batchTti.acceptance = evaluateBatchCombination(report.batchTti);
    const batchPage = await perfContext.newPage();
    wirePage(batchPage, network);
    await batchPage.goto(`${base}/#/batch`, { waitUntil: 'commit' });
    await batchPage.waitForFunction(() => document.documentElement.dataset.batchInteractive === '1', null, { timeout: 20000 });
    await sleep(300);
    await batchPage.screenshot({ path: path.join(SHOTS, 'batch-view.png') });
    report.screenshots.push('reports/shots/batch-view.png');

    const batchRun = await batchPage.evaluate(async () => window.__brailleProof.runBatch());
    report.batchRun = {
      total: batchRun.total,
      okCount: batchRun.okCount,
      errorDocs: batchRun.errorDocs,
      durationMs: Math.round(batchRun.durationMs),
      perDoc: batchRun.results.map((item) => ({ docId: item.docId, ok: item.ok, error: item.error ?? null, units: item.units ?? null, cells: item.cells ?? null, conflicts: item.conflicts ?? null })),
    };
    await batchPage.close().catch(() => {});
    await perfContext.close().catch(() => {});
    await perfBrowser.close().catch(() => {});
    await perfBrowserServer.close().catch(() => {});
    perfSampler.stop();

    // ---- Phase 7: reload determinism ----
    const reloadContext = await browser.newContext({
      viewport: { width: 1280, height: 800 },
      deviceScaleFactor: 1,
      cacheEnabled: false,
    });
    await reloadContext.addInitScript(SECURITY_INIT);
    for (const docId of ['FEAT-SINGLE-01', 'FEAT-MERGE-NEAR', 'FEAT-RELOAD-CANARY']) {
      const reloadPage = await reloadContext.newPage();
      const localRequests = [];
      wirePage(reloadPage, network, localRequests);
      const capture = async () => {
        const signature = await reloadPage.evaluate(() => window.__brailleProof.getSignature());
        return { signature, requests: [...localRequests].sort() };
      };
      await reloadPage.goto(`${base}/#/doc/${encodeURIComponent(docId)}`, { waitUntil: 'commit' });
      await waitDocReady(reloadPage, docId);
      await reloadPage.waitForLoadState('networkidle', { timeout: 5000 }).catch(() => {});
      await sleep(120);
      const first = await capture();
      localRequests.length = 0;
      await reloadPage.reload({ waitUntil: 'commit' });
      await waitDocReady(reloadPage, docId);
      await reloadPage.waitForLoadState('networkidle', { timeout: 5000 }).catch(() => {});
      await sleep(120);
      const second = await capture();
      localRequests.length = 0;
      await reloadPage.reload({ waitUntil: 'commit' });
      await waitDocReady(reloadPage, docId);
      await reloadPage.waitForLoadState('networkidle', { timeout: 5000 }).catch(() => {});
      await sleep(120);
      const third = await capture();
      const signatureEqual = JSON.stringify(first.signature) === JSON.stringify(second.signature) && JSON.stringify(second.signature) === JSON.stringify(third.signature);
      const pathSetEqual = JSON.stringify(first.requests) === JSON.stringify(second.requests) && JSON.stringify(second.requests) === JSON.stringify(third.requests);
      report.reload.push({ docId, signatureEqual, pathSetEqual, requestCount: first.requests.length, pass: signatureEqual && pathSetEqual });
      await reloadPage.close();
    }

    // ---- Final verdict ----
    const c = report.corpusConformance;
    const s = report.security;
    const exposurePass = report.exposureProbes.every((probe) => probe.pass);
    report.passed = c.docsChecked === manifest.count
      && c.attributionErrors === 0 && c.missingEntries === 0 && c.annotationMisplacements === 0
      && c.unitVisibilityErrors === 0
      && report.geometry.pass
      && report.narrowScroll?.pass === true
      && s.scriptExecEvents === 0
      && s.appEvalCalls === 0 && s.functionCalls === 0 && !s.xssCanaryFired
      && s.illegalHostRequests.length === 0 && s.nonWhitelistedDataRequests.length === 0
      && s.pageErrors.length === 0
      && s.glyphRender.failures.length === 0 && s.glyphRender.rendered > 0
      && exposurePass
      && report.batchRun.okCount === 100 && report.batchRun.errorDocs.length === 0
      && report.reload.every((item) => item.pass)
      && Object.values(report.performance.bands).every((band) => band.acceptance?.pass === true)
      && report.batchTti.acceptance?.pass === true;

    fs.writeFileSync(path.join(REPORTS, 'browser-verification.json'), `${JSON.stringify(report, null, 2)}\n`);
    fs.writeFileSync(path.join(REPORTS, 'browser-security-metrics.json'), `${JSON.stringify({
      scriptExecution: {
        totalEvents: s.scriptExecEvents,
        insertedScriptNodes: s.insertedScriptNodes,
        evalCalls: s.evalCalls,
        driverEvalCalls: s.driverEvalCalls,
        appEvalCalls: s.appEvalCalls,
        functionCalls: s.functionCalls,
        xssCanaryFired: s.xssCanaryFired,
        dataTriggeredScripts: s.dataTriggeredScripts,
      },
      network: { illegalHosts: s.illegalHostRequests, nonWhitelistedDataRequests: s.nonWhitelistedDataRequests, allDataPathsWhitelisted: s.allDataPathsWhitelisted, failedResponses: s.failedResponses },
      pageErrors: s.pageErrors,
      glyphRender: s.glyphRender,
    }, null, 2)}\n`);
    fs.writeFileSync(path.join(REPORTS, 'browser-performance.json'), `${JSON.stringify({
      perDoc: report.performance.docs,
      bands: report.performance.bands,
      batchTti: report.batchTti,
    }, null, 2)}\n`);
    fs.writeFileSync(path.join(REPORTS, 'browser-release-check.json'), `${JSON.stringify({
      exposureProbes: report.exposureProbes,
      exposurePass,
      reload: report.reload,
      geometry: { maxAbsDx: report.geometry.maxAbsDx, maxAbsDy: report.geometry.maxAbsDy, pass: report.geometry.pass, checkCount: report.geometry.checks.length },
      narrowScroll: report.narrowScroll,
    }, null, 2)}\n`);

    console.log('\n[e2e] summary');
    console.log(`  corpus docs: ${c.docsChecked}/${manifest.count} attributionErrors=${c.attributionErrors} missing=${c.missingEntries} annotationMisplaced=${c.annotationMisplacements}`);
    console.log(`  geometry checks=${report.geometry.checks.length} maxDx=${report.geometry.maxAbsDx}px maxDy=${report.geometry.maxAbsDy}px pass=${report.geometry.pass}`);
    console.log(`  narrowScroll pass=${report.narrowScroll?.pass}`);
    console.log(`  security scriptEvents=${s.scriptExecEvents} eval=${s.evalCalls}(app=${s.appEvalCalls},driver=${s.driverEvalCalls}) Function=${s.functionCalls} illegalHosts=${s.illegalHostRequests.length} nonWhitelist=${s.nonWhitelistedDataRequests.length} pageErrors=${s.pageErrors.length}`);
    console.log(`  glyphs rendered ${s.glyphRender.rendered}/${s.glyphRender.total}`);
    console.log(`  exposure probes pass=${exposurePass} (${report.exposureProbes.filter((p) => p.pass).length}/${report.exposureProbes.length})`);
    for (const row of report.performance.docs) console.log(`  perf ${row.docId} [${row.band}] P95=${row.p95Ms}ms peakRSS=${row.peakRendererRssMiB}MiB`);
    console.log(`  batch TTI P95=${report.batchTti.p95Ms}ms bundle=${report.batchTti.bundleSumKiB}KiB; run ok=${report.batchRun.okCount}/100`);
    for (const [band, bandSummary] of Object.entries(report.performance.bands)) {
      console.log(`  perf acceptance ${band}: ${bandSummary.acceptance.pass} combo=${bandSummary.acceptance.combo}`);
    }
    console.log(`  batch acceptance: ${report.batchTti.acceptance.pass} combo=${report.batchTti.acceptance.combo}`);
    console.log(`  reload: ${report.reload.map((item) => `${item.docId}:${item.pass}`).join(' ')}`);
    console.log(`  OVERALL passed=${report.passed}`);

    await browser.close().catch(() => {});
    await browserServer.close().catch(() => {});
    sampler.stop();
    server.child.kill('SIGTERM');
    process.exit(report.passed ? 0 : 1);
  } catch (error) {
    sampler.stop();
    perfSampler?.stop();
    await perfBrowser?.close().catch(() => {});
    await perfBrowserServer?.close().catch(() => {});
    await browser.close().catch(() => {});
    await browserServer?.close().catch(() => {});
    server.child.kill('SIGTERM');
    fs.writeFileSync(path.join(REPORTS, 'browser-verification.json'), `${JSON.stringify({ passed: false, fatalError: error instanceof Error ? error.stack : String(error) }, null, 2)}\n`);
    console.error('[e2e] fatal', error);
    process.exit(1);
  }
}

main();
