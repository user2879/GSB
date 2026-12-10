import { spawn } from 'node:child_process';
import { readFile, mkdir, writeFile } from 'node:fs/promises';
import { createServer } from 'node:net';
import { resolve } from 'node:path';
import { chromium } from 'playwright';

const root = process.cwd();
const corpus = JSON.parse(await readFile(resolve(root, 'data/annotations.corpus.json'), 'utf8'));
const policy = JSON.parse(await readFile(resolve(root, 'data/host-allowlist.json'), 'utf8'));
const summary = JSON.parse(await readFile(resolve(root, 'reports/corpus-summary.json'), 'utf8'));
const entries = corpus.entries;
const publishedEntries = entries.filter((entry) => entry.published);
const acceptedEntries = entries.filter((entry) => entry.sourceStatus === 'accepted');
const invalidEntries = entries.filter((entry) => entry.sourceStatus !== 'accepted');
const failures = [];
const checks = [];

function check(name, condition, detail) {
  checks.push({ name, passed: Boolean(condition), detail });
  if (!condition) failures.push({ name, detail });
}

function percentile(values, ratio) {
  const sorted = [...values].sort((left, right) => left - right);
  return sorted[Math.max(0, Math.ceil(sorted.length * ratio) - 1)] ?? 0;
}

async function freePort() {
  const server = createServer();
  await new Promise((done) => server.listen(0, '127.0.0.1', done));
  const address = server.address();
  const port = typeof address === 'object' && address ? address.port : 4317;
  await new Promise((done) => server.close(done));
  return port;
}

async function waitForServer(url) {
  for (let attempt = 0; attempt < 80; attempt += 1) {
    try {
      const response = await fetch(url);
      if (response.ok) return;
    } catch {
      // Server is still starting.
    }
    await new Promise((done) => setTimeout(done, 100));
  }
  throw new Error(`本地服务未启动：${url}`);
}

function normalize(value) {
  return value.replace(/\r\n/g, '\n').replace(/\s+/g, ' ').trim();
}

function longestPrefix(left, right) {
  const length = Math.min(left.length, right.length);
  let index = 0;
  while (index < length && left[index] === right[index]) index += 1;
  return index;
}

function expectedFields(entry) {
  return {
    annotationId: entry.annotationId,
    lesionType: entry.lesionType,
    location: entry.location,
    description: entry.description,
    sourceUrl: entry.sources.map((source) => source.url),
    sourceLabel: entry.sources.map((source) => source.label),
    reviewerSignature: entry.reviewerSignature,
  };
}

function comparePayload(entry, params) {
  const expected = expectedFields(entry);
  return {
    annotationId: params.get('annotationId') === expected.annotationId,
    lesionType: params.get('lesionType') === expected.lesionType,
    location: params.get('location') === expected.location,
    description: params.get('description') === expected.description,
    sourceUrl: JSON.stringify(params.getAll('sourceUrl')) === JSON.stringify(expected.sourceUrl),
    sourceLabel: JSON.stringify(params.getAll('sourceLabel')) === JSON.stringify(expected.sourceLabel),
    reviewerSignature: params.get('reviewerSignature') === expected.reviewerSignature,
  };
}

async function installSubmitMeasurement(page) {
  await page.evaluate(() => {
    window.__submitMeasure = { start: 0, visible: 0 };
    const button = document.querySelector('#submit-annotation');
    const status = document.querySelector('#submission-status-text');
    button?.addEventListener(
      'click',
      () => {
        window.__submitMeasure.start = performance.now();
      },
      { capture: true, once: true },
    );
    const observer = new MutationObserver(() => {
      if (status?.textContent === '已登记' && !window.__submitMeasure.visible) {
        window.__submitMeasure.visible = performance.now();
        observer.disconnect();
      }
    });
    if (status) observer.observe(status, { childList: true, subtree: true, characterData: true });
  });
}

async function readSubmitMeasurement(page) {
  return page.evaluate(() => window.__submitMeasure.visible - window.__submitMeasure.start);
}

async function waitForStatus(page, status) {
  await page.waitForFunction(
    (wanted) => document.querySelector('#submission-status')?.getAttribute('data-state') === wanted,
    status,
    { polling: 10, timeout: 10000 },
  );
}

async function measureEditor(browser, baseUrl, width, height, sampleEntries) {
  const page = await browser.newPage({ viewport: { width, height } });
  await page.addInitScript(() => {
    window.__cumulativeLayoutShift = 0;
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        if (!entry.hadRecentInput) window.__cumulativeLayoutShift += entry.value;
      }
    }).observe({ type: 'layout-shift', buffered: true });
  });

  const requestUrls = [];
  const submitted = new Map();
  let postCount = 0;
  page.on('request', (request) => {
    requestUrls.push(request.url());
    if (request.method() !== 'POST' || !request.url().endsWith('/api/registry')) return;
    postCount += 1;
    const params = new URLSearchParams(request.postData() ?? '');
    const annotationId = params.get('annotationId');
    if (annotationId) submitted.set(annotationId, params);
  });

  await page.goto(`${baseUrl}/`, { waitUntil: 'networkidle' });
  check(`编辑页 ${width}px 加载`, (await page.locator('#corpus-list .corpus-item').count()) === entries.length, entries.length);

  const geometryBefore = await page.evaluate(() => {
    const form = document.querySelector('#annotation-form').getBoundingClientRect();
    const source = document.querySelector('#source-list').getBoundingClientRect();
    const editor = document.querySelector('.editor-panel').getBoundingClientRect();
    return { formToSource: source.top - form.top, editorToSource: source.top - editor.top };
  });

  const times = [];
  let payloadMismatches = 0;
  for (const entry of sampleEntries) {
    await page.evaluate((id) => window.__annotationRegistry.select(id), entry.annotationId);
    await page.waitForFunction(() => document.querySelector('#submission-status-text')?.textContent === '尚未提交', null, { polling: 10 });
    await installSubmitMeasurement(page);
    await page.evaluate(() => document.querySelector('#submit-annotation').click());
    await waitForStatus(page, 'registered');
    times.push(await readSubmitMeasurement(page));
    const params = submitted.get(entry.annotationId);
    if (!params) {
      payloadMismatches += 1;
    } else {
      const comparison = comparePayload(entry, params);
      if (Object.values(comparison).some((matched) => !matched)) payloadMismatches += 1;
    }
  }

  const edgeIds = ['GSB-MB-0007', 'GSB-MB-0013', 'GSB-MB-0062'];
  for (const id of edgeIds) {
    if (submitted.has(id)) continue;
    const entry = entries.find((candidate) => candidate.annotationId === id);
    if (!entry) continue;
    await page.evaluate((nextId) => window.__annotationRegistry.select(nextId), id);
    await page.waitForFunction(() => document.querySelector('#submission-status-text')?.textContent === '尚未提交', null, { polling: 10 });
    await installSubmitMeasurement(page);
    await page.evaluate(() => document.querySelector('#submit-annotation').click());
    await waitForStatus(page, 'registered');
    times.push(await readSubmitMeasurement(page));
    const params = submitted.get(entry.annotationId);
    if (!params || Object.values(comparePayload(entry, params)).some((matched) => !matched)) payloadMismatches += 1;
  }

  const invalidResults = [];
  for (const entry of invalidEntries) {
    if (!entry) continue;
    const postsBefore = postCount;
    await page.evaluate((id) => window.__annotationRegistry.select(id), entry.annotationId);
    await page.waitForFunction(() => document.querySelector('#submission-status-text')?.textContent === '尚未提交', null, { polling: 10 });
    await page.locator('#submit-annotation').click();
    await waitForStatus(page, 'rejected');
    invalidResults.push({
      annotationId: entry.annotationId,
      status: entry.sourceStatus,
      detail: await page.locator('#submission-detail').innerText(),
      requestsSent: postCount - postsBefore,
      retainedDescription: (await page.locator('#description').inputValue()) === entry.description,
      retainedSignature: (await page.locator('#reviewer-signature').inputValue()) === entry.reviewerSignature,
    });
  }

  const geometryAfter = await page.evaluate(() => {
    const form = document.querySelector('#annotation-form').getBoundingClientRect();
    const source = document.querySelector('#source-list').getBoundingClientRect();
    const editor = document.querySelector('.editor-panel').getBoundingClientRect();
    return { formToSource: source.top - form.top, editorToSource: source.top - editor.top };
  });
  const cls = await page.evaluate(() => window.__cumulativeLayoutShift);
  const outsideWhitelist = requestUrls.filter((raw) => {
    const url = new URL(raw);
    return url.origin !== baseUrl || !['127.0.0.1', 'localhost'].includes(url.hostname);
  });
  const emptyPayload = submitted.get('GSB-MB-0062');
  const singlePayload = submitted.get('GSB-MB-0007');
  const duplicatePayload = submitted.get('GSB-MB-0013');

  await page.screenshot({ path: resolve(root, `reports/editor-${width}x${height}.png`), fullPage: false });
  await page.close();

  return {
    viewport: { width, height },
    submissions: times.length,
    p95Ms: percentile(times, 0.95),
    minMs: Math.min(...times),
    maxMs: Math.max(...times),
    payloadMismatches,
    invalidResults,
    emptyPayloadPreserved: emptyPayload?.get('description') === '' && emptyPayload?.getAll('sourceUrl').length > 0,
    singleSourcePayloadCount: singlePayload?.getAll('sourceUrl').length ?? 0,
    duplicateSourcePayloadCount: duplicatePayload?.getAll('sourceUrl').length ?? 0,
    geometryBefore,
    geometryAfter,
    cumulativeLayoutShift: cls,
    outsideWhitelistRequests: outsideWhitelist.length,
    requestCount: requestUrls.length,
  };
}

async function verifyBulk(browser, baseUrl) {
  const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
  let active = 0;
  let maxActive = 0;
  let posts = 0;
  const ids = new Set();
  await page.route('**/api/registry', async (route) => {
    const request = route.request();
    if (request.method() !== 'POST') {
      await route.continue();
      return;
    }
    posts += 1;
    active += 1;
    maxActive = Math.max(maxActive, active);
    const params = new URLSearchParams(request.postData() ?? '');
    const annotationId = params.get('annotationId');
    if (annotationId) ids.add(annotationId);
    await new Promise((done) => setTimeout(done, 20));
    await route.fulfill({ status: 201, contentType: 'application/json', body: '{"ok":true}' });
    active -= 1;
  });

  await page.goto(`${baseUrl}/`, { waitUntil: 'networkidle' });
  await page.evaluate(() => document.querySelector('#bulk-submit').click());
  const pendingCountAfterTrigger = Number(await page.locator('#pending-count').innerText());
  let maxQueueObserved = 0;
  let sawPendingStatus = false;
  let sawPrematureRegistered = false;
  const deadline = Date.now() + 20000;
  let finalState;
  while (Date.now() < deadline) {
    finalState = await page.evaluate(() => ({
      queue: window.__annotationRegistry.queue(),
      statuses: window.__annotationRegistry.statuses(),
      pendingText: document.querySelector('#pending-list')?.textContent,
    }));
    maxQueueObserved = Math.max(maxQueueObserved, finalState.queue.inflight.length);
    if (finalState.queue.pending.length > 0 || (finalState.pendingText ?? '').trim() !== '无') sawPendingStatus = true;
    if (finalState.queue.inflight.length > 8) sawPrematureRegistered = true;
    const values = Object.values(finalState.statuses);
    if (
      finalState.queue.inflight.length === 0 &&
      finalState.queue.pending.length === 0 &&
      values.every((record) => ['registered', 'rejected', 'idle', 'failed'].includes(record.status))
    ) {
      break;
    }
    await page.waitForTimeout(15);
  }
  const statusCounts = {};
  for (const record of Object.values(finalState?.statuses ?? {})) statusCounts[record.status] = (statusCounts[record.status] ?? 0) + 1;
  await page.close();
  return {
    posts,
    uniqueAnnotationIds: ids.size,
    maxActive,
    maxQueueObserved,
    pendingCountAfterTrigger,
    sawPendingStatus,
    sawPrematureRegistered,
    statusCounts,
    retainedCorpusBytes: summary.retainedBytes,
    retainedCorpusMiB: summary.retainedBytes / 1024 / 1024,
  };
}

async function verifyRetry(browser, baseUrl) {
  const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
  const firstId = 'GSB-MB-0240';
  const otherId = 'GSB-MB-0239';
  let firstPost = true;
  const bodies = new Map();
  const keys = new Map();
  await page.route('**/api/registry', async (route) => {
    const request = route.request();
    if (request.method() !== 'POST') {
      await route.continue();
      return;
    }
    const params = new URLSearchParams(request.postData() ?? '');
    const id = params.get('annotationId') ?? '';
    if (id === firstId) {
      if (!bodies.has(id)) bodies.set(id, []);
      bodies.get(id).push(request.postData() ?? '');
      keys.set(id, [...(keys.get(id) ?? []), request.headers()['idempotency-key'] ?? '']);
      if (firstPost) {
        firstPost = false;
        await route.abort('connectionfailed');
        return;
      }
    }
    await route.continue();
  });

  await page.goto(`${baseUrl}/`, { waitUntil: 'networkidle' });
  const firstEntry = entries.find((entry) => entry.annotationId === firstId);
  await page.evaluate((id) => window.__annotationRegistry.select(id), firstId);
  await page.waitForFunction(() => document.querySelector('#submission-status-text')?.textContent === '尚未提交', null, { polling: 10 });
  const initialDescription = firstEntry?.description ?? '';
  const initialSignature = firstEntry?.reviewerSignature ?? '';
  await page.locator('#submit-annotation').click();
  await waitForStatus(page, 'failed');

  await page.evaluate((id) => window.__annotationRegistry.select(id), otherId);
  await page.waitForFunction(() => document.querySelector('#submission-status-text')?.textContent === '尚未提交', null, { polling: 10 });
  await page.locator('#submit-annotation').click();
  await waitForStatus(page, 'registered');

  await page.evaluate((id) => window.__annotationRegistry.select(id), firstId);
  await page.locator('#description').fill('失败后修改的正文不应进入重试');
  await page.locator('#reviewer-signature').fill('失败后修改的签名');
  await page.locator('input[name="sourceUrl"]').first().fill('https://assets.mural-archive.example/changed-after-failure.jpg');
  await page.locator('#retry-button').click();
  await waitForStatus(page, 'registered');

  const receiptResponse = await page.request.get(`${baseUrl}/api/registry/receipts`);
  const receipts = await receiptResponse.json();
  const receiptCount = receipts.receipts.filter((receipt) => receipt.annotationId === firstId).length;
  const firstBody = bodies.get(firstId)?.[0] ?? '';
  const retryBody = bodies.get(firstId)?.[1] ?? '';
  const firstParams = new URLSearchParams(firstBody);
  const retryParams = new URLSearchParams(retryBody);
  await page.close();
  return {
    bodyBytesEqual: firstBody === retryBody,
    keyStable: keys.get(firstId)?.[0] === keys.get(firstId)?.[1],
    firstPayloadOriginal:
      firstParams.get('description') === initialDescription && firstParams.get('reviewerSignature') === initialSignature,
    retryPayloadOriginal:
      retryParams.get('description') === initialDescription && retryParams.get('reviewerSignature') === initialSignature,
    failedNoteReceiptCount: receiptCount,
    otherNoteRegisteredAfterFailure: receipts.receipts.some((receipt) => receipt.annotationId === otherId),
  };
}

async function verifyPublic(browser, baseUrl, width, height) {
  const page = await browser.newPage({ viewport: { width, height } });
  const requestUrls = [];
  const consoleErrors = [];
  page.on('request', (request) => requestUrls.push(request.url()));
  page.on('console', (message) => {
    if (message.type() === 'error') consoleErrors.push(message.text());
  });
  page.on('pageerror', (error) => consoleErrors.push(String(error)));
  await page.goto(`${baseUrl}/published/`, { waitUntil: 'networkidle' });
  await page.waitForFunction(() => document.body.dataset.publicReady === 'true');

  const metrics = await page.evaluate((expectedEntries) => {
    const normalizeText = (value) => value.replace(/\r\n/g, '\n').replace(/\s+/g, ' ').trim();
    let cards = 0;
    let exact = 0;
    let totalCharacters = 0;
    let matchedCharacters = 0;
    let expectedBlocks = 0;
    let matchedBlocks = 0;
    let completeSourceLists = 0;
    for (const entry of expectedEntries) {
      const card = document.querySelector(`[data-annotation-id="${entry.annotationId}"]`);
      if (!card) continue;
      cards += 1;
      const description = card.querySelector('[data-field="description"]');
      const visible = normalizeText(description?.innerText ?? '');
      const sourceText = normalizeText(entry.description);
      if (visible === sourceText) exact += 1;
      totalCharacters += sourceText.length;
      matchedCharacters += sourceText.length === 0 ? 0 : (() => {
        let index = 0;
        while (index < visible.length && index < sourceText.length && visible[index] === sourceText[index]) index += 1;
        return index;
      })();
      const blocks = entry.description === '' ? [] : entry.description.split('\n\n');
      expectedBlocks += blocks.length;
      const renderedBlocks = description?.querySelectorAll('[data-block-type]') ?? [];
      for (let index = 0; index < Math.min(blocks.length, renderedBlocks.length); index += 1) {
        const wanted = entry.blockTypes[index] === 'blockquote' ? 'blockquote' : 'paragraph';
        if (renderedBlocks[index]?.getAttribute('data-block-type') === wanted) matchedBlocks += 1;
      }
      const list = card.querySelector('.public-source-list');
      if (list && list.querySelectorAll('li').length === entry.sources.length) completeSourceLists += 1;
    }
    return {
      cards,
      exact,
      literalRate: totalCharacters === 0 ? 1 : matchedCharacters / totalCharacters,
      expectedBlocks,
      matchedBlocks,
      structureRate: expectedBlocks === 0 ? 1 : matchedBlocks / expectedBlocks,
      completeSourceLists,
      formCount: document.querySelectorAll('form').length,
      actionReferences: document.querySelectorAll('[action], [formaction]').length,
      unsafeExecuted: window.__muralUnsafe !== undefined,
      sourceOpened: window.__sourceOpened !== undefined,
    };
  }, publishedEntries);

  await page.screenshot({ path: resolve(root, `reports/public-${width}x${height}.png`), fullPage: false });
  await page.close();
  const outsideWhitelist = requestUrls.filter((raw) => !raw.startsWith(baseUrl));
  return {
    viewport: { width, height },
    ...metrics,
    consoleErrors,
    outsideWhitelistRequests: outsideWhitelist.length,
    requests: requestUrls.length,
  };
}

await mkdir(resolve(root, 'reports'), { recursive: true });
const port = await freePort();
const baseUrl = `http://127.0.0.1:${port}`;
const server = spawn(process.execPath, ['scripts/serve.mjs'], {
  cwd: root,
  env: { ...process.env, PORT: String(port), HOST: '127.0.0.1' },
  stdio: ['ignore', 'pipe', 'pipe'],
});
let serverError = '';
server.stderr.on('data', (chunk) => {
  serverError += chunk.toString();
});

let browser;
try {
  await waitForServer(`${baseUrl}/api/registry/health`);
  browser = await chromium.launch({ headless: true, args: ['--disable-dev-shm-usage'] });
  const sampleEntries = acceptedEntries;
  const wide = await measureEditor(browser, baseUrl, 1280, 800, sampleEntries);
  const narrow = await measureEditor(browser, baseUrl, 480, 900, sampleEntries);
  const bulk = await verifyBulk(browser, baseUrl);
  const retry = await verifyRetry(browser, baseUrl);
  const publicWide = await verifyPublic(browser, baseUrl, 1280, 800);
  const publicNarrow = await verifyPublic(browser, baseUrl, 480, 900);

  check('编辑页 1280 提交 P95 ≤ 90 ms', wide.p95Ms <= 90, wide.p95Ms);
  check('编辑页 480 提交 P95 ≤ 90 ms', narrow.p95Ms <= 90, narrow.p95Ms);
  check('窄视口相对宽视口 P95 增幅 ≤ 30%', (narrow.p95Ms / wide.p95Ms - 1) * 100 <= 30, (narrow.p95Ms / wide.p95Ms - 1) * 100);
  check('两视口载荷逐字段一致', wide.payloadMismatches === 0 && narrow.payloadMismatches === 0, {
    wide: wide.payloadMismatches,
    narrow: narrow.payloadMismatches,
  });
  check('两视口非白名单请求为 0', wide.outsideWhitelistRequests === 0 && narrow.outsideWhitelistRequests === 0, {
    wide: wide.outsideWhitelistRequests,
    narrow: narrow.outsideWhitelistRequests,
  });
  check(
    '非法来源均未发出请求且保留正文与签名',
    [...wide.invalidResults, ...narrow.invalidResults].every(
      (result) => result.requestsSent === 0 && result.retainedDescription && result.retainedSignature && result.detail.includes('来源地址不被接受'),
    ),
    [...wide.invalidResults, ...narrow.invalidResults],
  );
  check('空注记文本未被丢弃', wide.emptyPayloadPreserved && narrow.emptyPayloadPreserved, {
    wide: wide.emptyPayloadPreserved,
    narrow: narrow.emptyPayloadPreserved,
  });
  check('仅一个影像来源条目按一条送出', wide.singleSourcePayloadCount === 1 && narrow.singleSourcePayloadCount === 1, {
    wide: wide.singleSourcePayloadCount,
    narrow: narrow.singleSourcePayloadCount,
  });
  check('同名重复来源控件全部保留', wide.duplicateSourcePayloadCount === 2 && narrow.duplicateSourcePayloadCount === 2, {
    wide: wide.duplicateSourcePayloadCount,
    narrow: narrow.duplicateSourcePayloadCount,
  });
  check(
    '编辑区到来源列表位置偏差 ≤ 2 px',
    Math.abs(wide.geometryBefore.formToSource - narrow.geometryBefore.formToSource) <= 2 &&
      Math.abs(wide.geometryBefore.editorToSource - narrow.geometryBefore.editorToSource) <= 2,
    { wide: wide.geometryBefore, narrow: narrow.geometryBefore },
  );
  check('编辑页累计布局位移 ≤ 0.02', wide.cumulativeLayoutShift <= 0.02 && narrow.cumulativeLayoutShift <= 0.02, {
    wide: wide.cumulativeLayoutShift,
    narrow: narrow.cumulativeLayoutShift,
  });
  check('连续提交在途峰值不超过 8', bulk.maxActive <= 8 && bulk.maxQueueObserved <= 8, bulk);
  check('积压保持待提交状态且最终全部处理', bulk.sawPendingStatus && !bulk.sawPrematureRegistered, bulk);
  check('有效语料全部到达登记入口', bulk.uniqueAnnotationIds === acceptedEntries.length && bulk.posts === acceptedEntries.length, bulk);
  check('积压期间保留资料总占用 ≤ 48 MiB', bulk.retainedCorpusMiB <= 48, bulk.retainedCorpusMiB);
  check('失败重试载荷逐字节一致且幂等键稳定', retry.bodyBytesEqual && retry.keyStable, retry);
  check('失败重试保留原始正文与签名', retry.firstPayloadOriginal && retry.retryPayloadOriginal, retry);
  check('同一注记只产生一条已登记记录', retry.failedNoteReceiptCount === 1, retry.failedNoteReceiptCount);
  check('单条失败不影响其余注记', retry.otherNoteRegisteredAfterFailure, retry.otherNoteRegisteredAfterFailure);
  for (const result of [publicWide, publicNarrow]) {
    check(`公开成果页 ${result.viewport.width}px 打开并显示全部公开注记`, result.cards === publishedEntries.length, {
      cards: result.cards,
      expected: publishedEntries.length,
    });
    check(`公开成果页 ${result.viewport.width}px 字面一致率 ≥ 99%`, result.literalRate >= 0.99, result.literalRate);
    check(`公开成果页 ${result.viewport.width}px 结构保留率 ≥ 95%`, result.structureRate >= 0.95, result.structureRate);
    check(`公开成果页 ${result.viewport.width}px 来源列表完整`, result.completeSourceLists === publishedEntries.length, result.completeSourceLists);
    check(`公开成果页 ${result.viewport.width}px 无表单提交目标`, result.formCount === 0 && result.actionReferences === 0, {
      formCount: result.formCount,
      actionReferences: result.actionReferences,
    });
    check(`公开成果页 ${result.viewport.width}px 无非白名单请求`, result.outsideWhitelistRequests === 0, result.outsideWhitelistRequests);
    check(`公开成果页 ${result.viewport.width}px 无内容脚本执行`, !result.unsafeExecuted && !result.sourceOpened, result.consoleErrors);
  }

  const report = {
    generatedAt: new Date().toISOString(),
    passed: failures.length === 0,
    corpus: { count: entries.length, published: publishedEntries.length, retainedMiB: bulk.retainedCorpusMiB },
    editor: { wide, narrow, narrowP95IncreasePercent: (narrow.p95Ms / wide.p95Ms - 1) * 100 },
    bulk,
    retry,
    publicPage: { wide: publicWide, narrow: publicNarrow },
    checks,
    failures,
  };
  await writeFile(resolve(root, 'reports/browser-verification.json'), `${JSON.stringify(report, null, 2)}\n`, 'utf8');
  console.log(JSON.stringify({
    passed: report.passed,
    corpus: report.corpus,
    wideP95: wide.p95Ms,
    narrowP95: narrow.p95Ms,
    narrowIncrease: report.editor.narrowP95IncreasePercent,
    bulk,
    retry,
    publicWide: { cards: publicWide.cards, literalRate: publicWide.literalRate, structureRate: publicWide.structureRate },
    publicNarrow: { cards: publicNarrow.cards, literalRate: publicNarrow.literalRate, structureRate: publicNarrow.structureRate },
    failures,
  }, null, 2));
  if (failures.length > 0) process.exitCode = 1;
} catch (error) {
  const report = {
    generatedAt: new Date().toISOString(),
    passed: false,
    error: error instanceof Error ? `${error.message}\n${error.stack ?? ''}` : String(error),
    serverError,
    checks,
    failures,
  };
  await writeFile(resolve(root, 'reports/browser-verification.json'), `${JSON.stringify(report, null, 2)}\n`, 'utf8');
  console.error(report.error);
  if (serverError) console.error(serverError);
  process.exitCode = 1;
} finally {
  await browser?.close().catch(() => undefined);
  server.kill('SIGTERM');
}
