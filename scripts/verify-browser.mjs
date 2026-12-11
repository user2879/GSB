import { existsSync } from 'node:fs';
import { readFile, readdir, writeFile, mkdir } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { join } from 'node:path';
import { chromium } from 'playwright';

const port = 4191;
const origin = `http://127.0.0.1:${port}`;
const scorebook = JSON.parse(await readFile('public/data/scorebook.json', 'utf8'));
const releaseAudit = JSON.parse(await readFile('reports/release-audit.json', 'utf8'));
const allowedHosts = new Set(scorebook.allowlist.map((host) => host.toLowerCase()));
const rejectedIds = new Set(scorebook.items.filter((item) => item.status === 'rejected').map((item) => item.id));

function findChromeExecutable() {
  const candidates = [
    process.env.CHROMIUM_PATH,
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    chromium.executablePath(),
  ].filter(Boolean);
  for (const candidate of candidates) if (existsSync(candidate)) return candidate;
  return null;
}

async function discoverRuntimeChrome() {
  const base = '/home/zsl/.feedback/runtime-home';
  try {
    for (const directory of await readdir(base)) {
      for (const version of ['chromium-1259', 'chromium-1255', 'chromium-1252', 'chromium-1251']) {
        const candidate = join(base, directory, '.cache/ms-playwright', version, 'chrome-linux64/chrome');
        if (existsSync(candidate)) return candidate;
      }
    }
  } catch {
    return null;
  }
  return null;
}

const executablePath = findChromeExecutable() ?? (await discoverRuntimeChrome());
if (!executablePath) throw new Error('找不到 Chromium 可执行文件');
if (existsSync('.browser-libs/lib')) {
  process.env.LD_LIBRARY_PATH = `${process.cwd()}/.browser-libs/lib:${process.cwd()}/.browser-libs/lib/nss:${process.env.LD_LIBRARY_PATH ?? ''}`;
}

function allowedRequest(url) {
  try {
    const parsed = new URL(url);
    if (parsed.origin === origin) return true;
    return allowedHosts.has(parsed.hostname.toLowerCase());
  } catch {
    return true;
  }
}

async function waitForServer(url) {
  for (let attempt = 0; attempt < 100; attempt += 1) {
    try {
      const response = await fetch(url);
      if (response.ok) return;
    } catch {
      // Server is still starting.
    }
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error(`静态服务未能在 ${url} 启动`);
}

function maxAbsDifference(left, right) {
  if (left.length !== right.length) return Number.POSITIVE_INFINITY;
  return Math.max(0, ...left.map((value, index) => Math.abs(value - right[index])));
}

function p95(values) {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.max(0, Math.ceil(sorted.length * 0.95) - 1)];
}

const failures = [];
function expect(condition, message) {
  if (!condition) failures.push(message);
}

await mkdir('reports', { recursive: true });
const server = spawn(process.execPath, ['scripts/serve.mjs'], {
  env: { ...process.env, PORT: String(port), HOST: '127.0.0.1', DIST_DIR: 'dist' },
  stdio: ['ignore', 'pipe', 'pipe'],
});
let serverLog = '';
server.stdout.on('data', (chunk) => {
  serverLog += chunk.toString();
});
server.stderr.on('data', (chunk) => {
  serverLog += chunk.toString();
});

let browser;
try {
  await waitForServer(`${origin}/share/`);
  browser = await chromium.launch({ headless: true, executablePath, args: ['--no-sandbox'] });
  const viewportReports = {};

  for (const viewport of [
    { name: '1366x768', width: 1366, height: 768 },
    { name: '480x900', width: 480, height: 900 },
  ]) {
    const context = await browser.newContext({ viewport: { width: viewport.width, height: viewport.height } });
    const page = await context.newPage();
    const pageErrors = [];
    const consoleErrors = [];
    const dialogs = [];
    const requests = [];
    const offAllowlistRequests = [];
    page.on('pageerror', (error) => pageErrors.push(error.message));
    page.on('console', (message) => {
      if (message.type() === 'error') consoleErrors.push(message.text());
    });
    page.on('dialog', async (dialog) => {
      dialogs.push(dialog.message());
      await dialog.dismiss();
    });
    page.on('request', (request) => {
      requests.push(request.url());
      if (!allowedRequest(request.url())) offAllowlistRequests.push(request.url());
    });

    await page.goto(`${origin}/share/?fragment=SP-0001`, { waitUntil: 'networkidle' });
    await page.evaluate(() => window.__scorebook.ready);
    await page.evaluate(() => document.fonts.ready);
    const initialTops = await page.evaluate(() =>
      [...document.querySelectorAll('.score-card')].slice(0, 24).map((card) => card.getBoundingClientRect().top + scrollY),
    );
    await page.waitForTimeout(1_000);
    const finalTops = await page.evaluate(() =>
      [...document.querySelectorAll('.score-card')].slice(0, 24).map((card) => card.getBoundingClientRect().top + scrollY),
    );

    const pageAudit = await page.evaluate(async () => {
      const api = window.__scorebook;
      const audit = api.audit();
      const metrics = api.getMetrics();
      const items = api.getItems();
      const published = items.filter((item) => item.status === 'published');
      const rejected = items.filter((item) => item.status === 'rejected');
      const targetFailures = [];
      for (const item of published) {
        for (const target of api.getTargets(item.id)) if (!target.matches) targetFailures.push({ item: item.id, ...target });
      }
      const attachmentIds = [...document.querySelectorAll('[data-attachment-id]')]
        .map((node) => node.getAttribute('data-attachment-id') ?? '');
      const branchOptions = [...document.querySelectorAll('#branch-filter option')].map((option) => option.value).filter(Boolean);
      const voiceOptions = [...document.querySelectorAll('#voice-filter option')].map((option) => option.value).filter(Boolean);
      const candidates = api.getFilterCandidates();
      const cards = [...document.querySelectorAll('.score-card')];
      const orderMatches = cards.length === items.length && cards.every((card, index) => card.dataset.fragmentId === items[index].id);
      const rejectedPlaceholders = cards
        .filter((card) => card.dataset.status === 'rejected')
        .map((card) => ({
          id: card.dataset.fragmentId,
          text: card.textContent ?? '',
          interactive: card.querySelectorAll('a[href], audio[src], source[src], button, input, select, textarea, img').length,
          overflow: (() => {
            const note = card.querySelector('.rejected-note');
            return note ? note.scrollWidth > note.clientWidth + 1 : false;
          })(),
        }));
      const overflowCards = cards.filter((card) => card.scrollWidth > card.clientWidth + 1).length;
      const publicPreviewLinks = [...document.querySelectorAll('a[href]')]
        .map((anchor) => anchor.getAttribute('href') ?? '')
        .filter((href) => /\/preview(?:\/|$)/.test(href)).length;
      const privateMarkers = (document.querySelector('main')?.textContent ?? '').match(/sourceMappingURL|node_modules|\/home\/|\/preview\/|debug\.html/gi)?.length ?? 0;
      const selectedVoice = candidates.voices[0] ?? '';
      let filterResult = null;
      if (selectedVoice) {
        api.filter({ branchId: '', voice: selectedVoice, keyword: '' });
        const visibleCards = cards.filter((card) => !card.hidden);
        filterResult = {
          visible: visibleCards.length,
          allPublished: visibleCards.every((card) => card.dataset.status === 'published'),
          allMatchVoice: visibleCards.every((card) => (card.dataset.voices ?? '').split('|').includes(selectedVoice)),
          visibleRejected: visibleCards.filter((card) => card.dataset.status === 'rejected').length,
        };
      }
      api.filter({ branchId: '', voice: '', keyword: '返场' });
      const keywordVisible = cards.filter((card) => !card.hidden);
      const keywordFilter = {
        visible: keywordVisible.length,
        allPublished: keywordVisible.every((card) => card.dataset.status === 'published'),
        allContainKeyword: keywordVisible.every((card) => `${card.dataset.caption} ${card.dataset.visibleText}`.includes('返场')),
      };
      api.clearFilters();
      const afterClear = {
        visibleRejected: cards.filter((card) => !card.hidden && card.dataset.status === 'rejected').length,
        total: cards.filter((card) => !card.hidden).length,
      };
      return {
        audit,
        metrics,
        targetFailures,
        attachmentIds,
        branchOptions,
        voiceOptions,
        candidates,
        orderMatches,
        rejectedPlaceholders,
        overflowCards,
        publicPreviewLinks,
        privateMarkers,
        filterResult,
        keywordFilter,
        afterClear,
        fontsReady: document.fonts.check('16px "Scorebook CJK"', '共享谱页'),
        scrollY,
        bodyScrollWidth: document.body.scrollWidth,
        innerWidth,
        itemCount: items.length,
        publishedCount: published.length,
        rejectedCount: rejected.length,
        domScriptsInBody: document.body.querySelectorAll('script').length,
        injectedMarkers: [window.__fragmentExecuted, window.__injected, window.__scorebookInjected].filter(Boolean).length,
      };
    });

    const positionShift = maxAbsDifference(initialTops, finalTops);
    const decodedRequests = [...new Set(requests)];
    const pageReport = {
      viewport: viewport.name,
      pageAudit,
      positionShift,
      offAllowlistRequests: [...new Set(offAllowlistRequests)],
      pageErrors,
      consoleErrors,
      dialogs,
      requests: decodedRequests,
    };
    viewportReports[viewport.name] = pageReport;

    expect(pageAudit.audit.totalOrderMatches, `${viewport.name}: 片段顺序不一致`);
    expect(pageAudit.orderMatches, `${viewport.name}: DOM 条目与片段编号未一一对应`);
    expect(pageAudit.audit.visibleTextAgreement >= 99.5, `${viewport.name}: 可见文字一致率不足`);
    expect(pageAudit.audit.attachmentMismatches === 0 && pageAudit.targetFailures.length === 0, `${viewport.name}: 附件目标错配`);
    expect(pageAudit.audit.inlineOwnershipMismatches === 0, `${viewport.name}: 附件归属错配`);
    expect(pageAudit.audit.inlineStructureMismatches === 0, `${viewport.name}: 行内结构错配`);
    expect(pageAudit.audit.voiceMarkerMismatches === 0, `${viewport.name}: 声部标记结构错配`);
    expect(pageAudit.audit.linkTextMismatches === 0, `${viewport.name}: 图注链接文字被裁剪或改写`);
    expect(pageAudit.audit.attachmentNameMismatches === 0, `${viewport.name}: 附件显示名被裁剪或改写`);
    expect(pageAudit.audit.rejectedWithInteractiveTargets === 0, `${viewport.name}: 拒绝项出现可点击目标`);
    expect(pageAudit.audit.rejectedAttachmentIds === 0, `${viewport.name}: 拒绝项编号进入附件入口`);
    expect(pageAudit.rejectedPlaceholders.length === pageAudit.rejectedCount, `${viewport.name}: 拒绝占位数量不一致`);
    expect(pageAudit.rejectedPlaceholders.every((item) => item.text.includes(item.id) && item.interactive === 0), `${viewport.name}: 占位缺少编号或含交互目标`);
    expect(pageAudit.rejectedPlaceholders.every((item) => !item.overflow), `${viewport.name}: 窄屏占位文字溢出`);
    expect(pageAudit.overflowCards === 0, `${viewport.name}: 卡片横向溢出`);
    expect(pageAudit.bodyScrollWidth <= pageAudit.innerWidth + 1, `${viewport.name}: 页面横向滚动`);
    expect(pageAudit.publicPreviewLinks === 0, `${viewport.name}: 公开页暴露预览入口`);
    expect(pageAudit.privateMarkers === 0, `${viewport.name}: 公开正文出现内部标记`);
    expect(pageAudit.audit.filterCandidatesFromRejected === 0, `${viewport.name}: 筛选候选含拒绝项`);
    expect(pageAudit.filterResult?.allPublished && pageAudit.filterResult?.allMatchVoice, `${viewport.name}: 声部筛选串入拒绝或错误条目`);
    expect(pageAudit.filterResult?.visibleRejected === 0, `${viewport.name}: 声部筛选显示拒绝片段`);
    expect(pageAudit.keywordFilter.allPublished && pageAudit.keywordFilter.allContainKeyword, `${viewport.name}: 关键词筛选结果错误`);
    expect(pageAudit.afterClear.visibleRejected === pageAudit.rejectedCount, `${viewport.name}: 清除筛选后拒绝占位未恢复`);
    expect(pageAudit.fontsReady, `${viewport.name}: 中文字体未就绪`);
    expect(pageAudit.scrollY === 0, `${viewport.name}: 片段载入触发页面跳转`);
    expect(pageAudit.domScriptsInBody === 0, `${viewport.name}: 片段正文插入脚本标签`);
    expect(pageAudit.injectedMarkers === 0, `${viewport.name}: 共享参数或片段触发了注入标记`);
    expect(pageAudit.metrics.scriptExecutionSignals === 0, `${viewport.name}: 脚本执行信号非零`);
    expect(pageAudit.metrics.cspViolations === 0, `${viewport.name}: CSP 违规非零`);
    expect(pageAudit.metrics.offAllowlistRequests === 0 && offAllowlistRequests.length === 0, `${viewport.name}: 出现清单外请求`);
    expect(pageAudit.metrics.cls <= 0.05, `${viewport.name}: CLS 超限 ${pageAudit.metrics.cls}`);
    expect(positionShift <= 24, `${viewport.name}: 已呈现片段位置偏移 ${positionShift}px`);
    expect(pageErrors.length === 0, `${viewport.name}: 页面异常 ${pageErrors.join('; ')}`);
    expect(consoleErrors.length === 0, `${viewport.name}: 控制台错误 ${consoleErrors.join('; ')}`);
    expect(dialogs.length === 0, `${viewport.name}: 出现对话框`);
    expect(attachmentIdsDoNotContainRejected(pageAudit.attachmentIds), `${viewport.name}: 附件编号引用了拒绝片段`);

    await page.screenshot({ path: `reports/share-${viewport.name}.png`, fullPage: false });
    await context.close();
  }

  const desktop = viewportReports['1366x768'].pageAudit.metrics;
  const mobile = viewportReports['480x900'].pageAudit.metrics;
  const sizeKiB = releaseAudit.firstScreenKiB;
  const p95Limit = sizeKiB <= 220 ? 60 : sizeKiB <= 300 ? 45 : -1;
  const p95Values = [desktop.p95ItemMs, mobile.p95ItemMs];
  const narrowIncrease = desktop.p95ItemMs > 0 ? (mobile.p95ItemMs - desktop.p95ItemMs) / desktop.p95ItemMs : 0;
  expect(sizeKiB <= 300 && p95Limit > 0, `首屏体积 ${sizeKiB} KiB 超出允许组合`);
  expect(p95Values.every((value) => value <= p95Limit), `片段呈现 P95 超限：${p95Values.join(' / ')} ms，限制 ${p95Limit} ms`);
  expect(narrowIncrease <= 0.4, `窄屏 P95 增幅 ${(narrowIncrease * 100).toFixed(1)}% 超过 40%`);

  const previewContext = await browser.newContext({ viewport: { width: 1366, height: 768 } });
  const previewPage = await previewContext.newPage();
  const previewErrors = [];
  previewPage.on('pageerror', (error) => previewErrors.push(error.message));
  await previewPage.goto(`${origin}/preview/`, { waitUntil: 'networkidle' });
  await previewPage.evaluate(() => window.__scorebook.ready);
  await previewPage.waitForTimeout(500);
  const previewAudit = await previewPage.evaluate(() => ({
    audit: window.__scorebook.audit(),
    metrics: window.__scorebook.getMetrics(),
    controls: document.querySelectorAll('[contenteditable="true"], input, select, textarea, button').length,
    visiblePreviewLinks: [...document.querySelectorAll('a[href]')].map((anchor) => anchor.getAttribute('href') ?? '').filter((href) => /\/preview(?:\/|$)/.test(href)).length,
    targets: Object.fromEntries(
      window.__scorebook
        .getItems()
        .filter((item) => item.status === 'published')
        .slice(0, 40)
        .map((item) => [item.id, window.__scorebook.getTargets(item.id)]),
    ),
  }));
  await previewPage.screenshot({ path: 'reports/preview-1366x768.png', fullPage: false });
  await previewContext.close();
  expect(previewAudit.audit.attachmentMismatches === 0, '预览页附件错配非零');
  expect(previewAudit.audit.visibleTextAgreement >= 99.5, '预览页可见文字一致率不足');
  expect(previewAudit.controls === 0, '只读预览暴露编辑控件');
  expect(previewAudit.visiblePreviewLinks === 0, '预览页暴露内部预览资源入口');
  expect(previewErrors.length === 0, `预览页异常：${previewErrors.join('; ')}`);

  const shareSampleTargets = await (async () => {
    const context = await browser.newContext({ viewport: { width: 1366, height: 768 } });
    const page = await context.newPage();
    await page.goto(`${origin}/share/`, { waitUntil: 'networkidle' });
    await page.evaluate(() => window.__scorebook.ready);
    const targets = await page.evaluate(() =>
      Object.fromEntries(
        window.__scorebook
          .getItems()
          .filter((item) => item.status === 'published')
          .slice(0, 40)
          .map((item) => [item.id, window.__scorebook.getTargets(item.id)]),
      ),
    );
    await context.close();
    return targets;
  })();
  const crossRouteMismatches = Object.entries(previewAudit.targets).filter(([id, targets]) => {
    const shareTargets = shareSampleTargets[id];
    return JSON.stringify(targets) !== JSON.stringify(shareTargets);
  }).length;
  expect(crossRouteMismatches === 0, '同一附件在预览与分享页落定目标不一致');

  const injectionContext = await browser.newContext({ viewport: { width: 480, height: 900 } });
  const injectionPage = await injectionContext.newPage();
  const injectionRequests = [];
  const injectionErrors = [];
  const injectionDialogs = [];
  injectionPage.on('request', (request) => injectionRequests.push(request.url()));
  injectionPage.on('pageerror', (error) => injectionErrors.push(error.message));
  injectionPage.on('dialog', async (dialog) => {
    injectionDialogs.push(dialog.message());
    await dialog.dismiss();
  });
  const injectionPayload = '<script>window.__injected=1</script>';
  await injectionPage.goto(
    `${origin}/share/?q=${encodeURIComponent(injectionPayload)}&fragment=${encodeURIComponent('SP-0001"><img src=x onerror=alert(1)>')}&next=${encodeURIComponent('https://evil.example/steal')}`,
    { waitUntil: 'networkidle' },
  );
  await injectionPage.evaluate(() => window.__scorebook.ready);
  await injectionPage.waitForTimeout(300);
  const injection = await injectionPage.evaluate((payload) => ({
    fieldValue: document.querySelector('#keyword-filter')?.value ?? '',
    expectedValue: payload,
    marker: Boolean(window.__injected),
    bodyExecutable: document.body.querySelectorAll('script, iframe, object, embed').length,
    highlightedOutsidePublished: Boolean(document.querySelector('.score-card.is-targeted[data-status="rejected"]')),
    scrollY,
  }), injectionPayload);
  await injectionContext.close();
  expect(injection.fieldValue === injection.expectedValue, '共享参数未按纯文本回填');
  expect(!injection.marker && injection.bodyExecutable === 0, '共享参数回注触发脚本或嵌入内容');
  expect(!injection.highlightedOutsidePublished, '无效片段参数定位到拒绝项');
  expect(injection.scrollY === 0, '共享参数导致页面跳转');
  expect(injectionErrors.length === 0 && injectionDialogs.length === 0, '共享参数触发页面异常或对话框');
  expect(injectionRequests.every(allowedRequest), '共享参数触发清单外请求');

  const totalAttachmentMismatches = Object.values(viewportReports).reduce(
    (sum, item) => sum + item.pageAudit.audit.attachmentMismatches,
    0,
  );
  const minimumVisibleAgreement = Math.min(
    ...Object.values(viewportReports).map((item) => item.pageAudit.audit.visibleTextAgreement),
  );
  const totalScriptSignals = Object.values(viewportReports).reduce(
    (sum, item) => sum + item.pageAudit.metrics.scriptExecutionSignals,
    0,
  );
  const totalOffAllowlist = Object.values(viewportReports).reduce(
    (sum, item) => sum + item.offAllowlistRequests.length,
    0,
  );
  const result = {
    generatedAt: new Date().toISOString(),
    passed: failures.length === 0,
    failures,
    size: {
      firstScreenAssets: releaseAudit.firstScreenAssets,
      firstScreenBytes: releaseAudit.firstScreenBytes,
      firstScreenKiB: sizeKiB,
      allowedCombination: sizeKiB <= 220 ? '<=220 KiB / P95<=60 ms' : '220–300 KiB / P95<=45 ms',
      p95LimitMs: p95Limit,
      desktopP95Ms: desktop.p95ItemMs,
      mobileP95Ms: mobile.p95ItemMs,
      narrowIncrease,
    },
    viewports: viewportReports,
    preview: { ...previewAudit, errors: previewErrors },
    crossRouteMismatches,
    shareParameterInjection: { injection, errors: injectionErrors, dialogs: injectionDialogs, requests: injectionRequests },
    executablePath,
  };
  await writeFile('reports/browser-verification.json', `${JSON.stringify(result, null, 2)}\n`);
  await writeFile(
    'reports/browser-verification.md',
    [
      '# 浏览器验收结果',
      '',
      `- 结论：${result.passed ? '通过' : '未通过'}`,
      `- 首屏脚本与样式：${sizeKiB.toFixed(1)} KiB；P95 ${desktop.p95ItemMs.toFixed(2)} ms（1366×768）/ ${mobile.p95ItemMs.toFixed(2)} ms（480×900）`,
      `- 窄屏 P95 增幅：${(narrowIncrease * 100).toFixed(1)}%`,
      `- 附件错配：${totalAttachmentMismatches}`,
      `- 可见文字一致率：${minimumVisibleAgreement.toFixed(2)}%`,
      `- CLS：${Object.entries(viewportReports).map(([name, item]) => `${name} ${item.pageAudit.metrics.cls.toFixed(4)}`).join(' / ')}`,
      `- 平台/脚本注入/外联请求：${totalScriptSignals} / ${totalOffAllowlist}`,
      `- 预览/分享附件目标一致：${crossRouteMismatches === 0 ? '是' : '否'}`,
      `- 失败项：${failures.length ? failures.join('；') : '无'}`,
      '',
    ].join('\n'),
  );

  if (failures.length) {
    console.error(failures.join('\n'));
    process.exitCode = 1;
  } else {
    process.stdout.write(
      `browser verification passed: ${sizeKiB.toFixed(1)} KiB, P95 ` +
        `${desktop.p95ItemMs.toFixed(2)}/${mobile.p95ItemMs.toFixed(2)} ms, ` +
        `CLS ${Object.values(viewportReports).map((item) => item.pageAudit.metrics.cls.toFixed(4)).join('/')}\n`,
    );
  }
} finally {
  if (browser) await browser.close();
  server.kill('SIGTERM');
}

function attachmentIdsDoNotContainRejected(ids) {
  return ids.every((id) => ![...rejectedIds].some((rejected) => id.startsWith(`${rejected}-`) || id === rejected));
}
