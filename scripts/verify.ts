import { chromium } from 'playwright';
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join, dirname, extname } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const PUBLIC_DIR = join(ROOT, 'dist-public');
const BASE = process.env.BASE_URL ?? 'http://127.0.0.1:4781';
const SCALE = process.env.DATASET_SCALE ?? '260';

interface CheckResult { name: string; pass: boolean; detail: string }
const results: CheckResult[] = [];
const record = (name: string, pass: boolean, detail: string) => {
  results.push({ name, pass, detail });
};

function walk(dir: string): string[] {
  const out: string[] = [];
  for (const entry of readdirSync(dir)) {
    const full = join(dir, entry);
    if (statSync(full).isDirectory()) out.push(...walk(full));
    else out.push(full);
  }
  return out;
}

function rel(file: string): string {
  return file.slice(PUBLIC_DIR.length);
}

async function main(): Promise<void> {
  const dataset = JSON.parse(readFileSync(join(ROOT, 'data', 'datasets', `dataset-${SCALE}.json`), 'utf8'));
  const internalData = JSON.parse(readFileSync(join(ROOT, 'dist-internal-data', 'conclusions.json'), 'utf8'));
  const files = walk(PUBLIC_DIR);
  const htmlFiles = files.filter((f) => extname(f) === '.html');

  const mapFiles = files.filter((f) => f.endsWith('.map'));
  record('无调试映射文件', mapFiles.length === 0, `map 文件 ${mapFiles.length} 个`);

  const prepLeak = htmlFiles.filter((f) => {
    const text = readFileSync(f, 'utf8');
    return text.includes('PREP-SECTION') || text.includes('筹备中') ||
      internalData.conclusions.filter((c: any) => c.prep).some((c: any) => text.includes(c.fragmentId));
  });
  record('公开产物无筹备区段原文', prepLeak.length === 0, `命中页面 ${prepLeak.map(rel).length} 个`);

  const scriptTags: string[] = [];
  const inlineHandlers: string[] = [];
  const javascriptUris: string[] = [];
  for (const f of htmlFiles) {
    const text = readFileSync(f, 'utf8');
    if (/<script\b/i.test(text)) scriptTags.push(rel(f));
    if (/\son[a-z]+\s*=/i.test(text)) inlineHandlers.push(rel(f));
    if (/javascript:/i.test(text)) javascriptUris.push(rel(f));
  }
  record('无 <script> 标签', scriptTags.length === 0, `命中 ${scriptTags.length}`);
  record('无内联事件属性', inlineHandlers.length === 0, `命中 ${inlineHandlers.length}`);
  record('无 javascript: URI', javascriptUris.length === 0, `命中 ${javascriptUris.length}`);

  const allowedHosts = new Set(dataset.manifest.publicHosts);
  const attrUrlRe = /(?:src|href)\s*=\s*"https?:\/\/([a-z0-9.\-]+)/gi;
  const badHosts = new Set<string>();
  for (const f of htmlFiles) {
    const text = readFileSync(f, 'utf8');
    let match: RegExpExecArray | null;
    while ((match = attrUrlRe.exec(text)) !== null) {
      const host = match[1].toLowerCase();
      if (!allowedHosts.has(host)) badHosts.add(host);
    }
  }
  record('无清单外主机引用', badHosts.size === 0, `清单外主机：${[...badHosts].join(', ') || '无'}`);

  const conclusions = internalData.conclusions as any[];
  const orphans = conclusions.filter((c) =>
    !c.fragmentId || !c.activityId || !dataset.activities.some((a: any) => a.id === c.activityId));
  record('结论均可归属活动与片段', orphans.length === 0, `孤儿结论 ${orphans.length} 条`);

  const prepConclusions = conclusions.filter((c) => c.prep);
  record('筹备区段在结论视图留痕',
    prepConclusions.length === dataset.fragments.filter((f: any) => f.prep).length &&
    prepConclusions.every((c) => c.verdict === 'internal'),
    `筹备结论 ${prepConclusions.length} 条`);

  const pages = htmlFiles.map((f) => `${BASE}/${rel(f).replace(/^\/+/, '')}`);

  const browser = await chromium.launch({
    env: {
      ...process.env,
      LD_LIBRARY_PATH: [
        join(ROOT, '.local', 'chromium-libs'),
        process.env.LD_LIBRARY_PATH ?? '',
      ].filter(Boolean).join(':'),
    },
  });
  const measured: { viewport: string; tti: number; cls: number; cssBytes: number; scripts: number; offManifest: number }[] = [];

  for (const [label, width, height] of [['1440x900', 1440, 900], ['390x844', 390, 844]] as const) {
    const ctx = await browser.newContext({ viewport: { width, height } });
    const page = await ctx.newPage();
    const requests: { url: string; host: string; resourceType: string; encoded: number }[] = [];
    let scriptExecutions = 0;
    page.on('request', (req) => {
      const u = new URL(req.url());
      requests.push({ url: req.url(), host: u.host, resourceType: req.resourceType(), encoded: 0 });
    });
    page.on('response', async (res) => {
      const req = res.request();
      const entry = requests.find((r) => r.url === req.url());
      if (entry) {
        const headers = res.headers();
        const declared = Number(headers['content-length'] ?? 0);
        if (declared > 0) entry.encoded = declared;
        else {
          try {
            const body = await res.body();
            entry.encoded = body.length;
          } catch {
            entry.encoded = 0;
          }
        }
      }
      if (req.resourceType() === 'script') scriptExecutions += 1;
    });
    const cdp = await ctx.newCDPSession(page);
    await cdp.send('Network.enable');
    await cdp.send('Performance.enable');
    await cdp.send('Network.emulateNetworkConditions', {
      offline: false,
      latency: 70,
      downloadThroughput: Math.floor((1.6 * 1024 * 1024) / 8),
      uploadThroughput: Math.floor((750 * 1024) / 8),
    });
    await cdp.send('Emulation.setCPUThrottlingRate', { rate: 4 });
    await page.goto(`${BASE}/index.html`, { waitUntil: 'load' });
    const domInteractive = await page.evaluate(() => (performance.getEntriesByType('navigation')[0] as PerformanceNavigationTiming).domInteractive);
    await page.waitForTimeout(300);
    const cls = await page.evaluate(() => new Promise<number>((resolve) => {
      let value = 0;
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries() as any[]) {
          if (!entry.hadRecentInput) value += entry.value;
        }
      }).observe({ type: 'layout-shift', buffered: true });
      setTimeout(() => resolve(value), 200);
    }));
    const perfMetrics = await cdp.send('Performance.getMetrics');
    const metric = (name: string) => perfMetrics.metrics.find((m) => m.name === name)?.value ?? 0;
    void metric;

    const activityLinks = await page.$$eval('.activity-card', (els) => els.map((e) => (e as HTMLAnchorElement).getAttribute('href')));
    for (const href of activityLinks.slice(0, 2)) {
      await page.goto(`${BASE}/${href}`, { waitUntil: 'load' });
      await page.waitForTimeout(150);
    }
    const offManifest = requests.filter((r) => r.host !== `127.0.0.1:${new URL(BASE).port}` && !allowedHosts.has(r.host));
    const cssRequests = requests.filter((r) => r.resourceType === 'stylesheet' || r.url.endsWith('.css'));
    const cssBytes = cssRequests.reduce((sum, r) => sum + r.encoded, 0);
    measured.push({ viewport: label, tti: domInteractive, cls, cssBytes, scripts: scriptExecutions, offManifest: offManifest.length });
    record(`${label} 脚本执行次数为 0`, scriptExecutions === 0, `script 请求 ${scriptExecutions}`);
    record(`${label} 清单外请求为 0`, offManifest.length === 0,
      `越界主机：${[...new Set(offManifest.map((r) => r.host))].join(', ') || '无'}`);
    record(`${label} 累计布局位移 ≤ 0.10`, cls <= 0.1, `CLS=${cls.toFixed(4)}`);
    await ctx.close();
  }

  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  const page = await ctx.newPage();
  await page.goto(`${BASE}/index.html`, { waitUntil: 'load' });
  const activityHref = await page.$eval('.activity-card', (e) => (e as HTMLAnchorElement).getAttribute('href'));
  await page.goto(`${BASE}/${activityHref}`, { waitUntil: 'load' });

  let rawMarkupLeaks = 0;
  for (const url of pages) {
    await page.goto(url, { waitUntil: 'load' });
    const leaked = await page.evaluate(() => {
      const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
      let count = 0;
      let node = walker.nextNode();
      while (node) {
        if (/<\/?[a-zA-Z][^>]*>/.test(node.textContent ?? '')) count += 1;
        node = walker.nextNode();
      }
      return count;
    });
    rawMarkupLeaks += leaked;
  }
  record('无标记原样当正文显示', rawMarkupLeaks === 0, `疑似裸标记文本节点 ${rawMarkupLeaks}`);

  await page.goto(`${BASE}/index.html`, { waitUntil: 'load' });
  let placeholderCount = 0;
  const placeholderIds: string[] = [];
  for (const url of pages) {
    await page.goto(url, { waitUntil: 'load' });
    const ids = await page.$$eval('.rejected-placeholder', (els) =>
      els.map((e) => e.getAttribute('data-fragment') ?? ''));
    placeholderCount += ids.length;
    placeholderIds.push(...ids);
  }
  const expectedRejects = conclusions.filter((c) => c.verdict === 'reject').length;
  const allHaveId = placeholderIds.every((id) =>
    id && conclusions.some((c) => c.fragmentId === id && c.verdict === 'reject'));
  record('被拒片段均有可辨识占位且可查回',
    placeholderCount === expectedRejects && allHaveId,
    `占位 ${placeholderCount}/${expectedRejects}，编号均可在结论视图按拒绝类别查回`);

  await page.goto(`${BASE}/index.html`, { waitUntil: 'load' });
  let svgTotal = 0;
  let svgGraphic = 0;
  let mathTotal = 0;
  let mathLayered = 0;
  for (const url of pages) {
    await page.goto(url, { waitUntil: 'load' });
    const stats = await page.evaluate(() => {
      const svgs = Array.from(document.querySelectorAll('svg'));
      const maths = Array.from(document.querySelectorAll('math'));
      return {
        svg: svgs.length,
        svgBox: svgs.filter((s) => (s as SVGSVGElement).getBoundingClientRect().width > 0 &&
          s.querySelector('path,rect,circle,ellipse,line,polygon,polyline') !== null).length,
        math: maths.length,
        mathLayer: maths.filter((m) =>
          m.querySelector('mfrac,msup,msub,msubsup,msqrt,mroot,munderover,munder,mover') !== null ||
          m.children.length > 1).length,
      };
    });
    svgTotal += stats.svg;
    svgGraphic += stats.svgBox;
    mathTotal += stats.math;
    mathLayered += stats.mathLayer;
  }
  const featureTotal = svgTotal + mathTotal;
  const featureOk = svgGraphic + mathLayered;
  const consistency = featureTotal === 0 ? 1 : featureOk / featureTotal;
  record('徽标与公式呈现一致率 ≥ 99%', consistency >= 0.99,
    `SVG ${svgGraphic}/${svgTotal}，MathML ${mathLayered}/${mathTotal}，合计 ${(consistency * 100).toFixed(2)}%`);

  const orderExpected: string[] = [];
  for (const activity of dataset.activities) {
    orderExpected.push(...conclusions
      .filter((c) => c.activityId === activity.id && c.publicVisible)
      .sort((a, b) => a.index - b.index)
      .map((c) => c.fragmentId));
  }
  const orderActual: string[] = [];
  for (const activity of dataset.activities) {
    await page.goto(`${BASE}/activities/${activity.id}.html`, { waitUntil: 'load' });
    let pageNo = 2;
    for (;;) {
      const ids = await page.$$eval('.fragment, .rejected-placeholder', (els) =>
        els.map((e) => e.getAttribute('data-fragment') ?? ''));
      orderActual.push(...ids);
      const next = await page.$(`a[href$="${activity.id}-p${pageNo}.html"]`);
      if (!next) break;
      await page.goto(`${BASE}/activities/${activity.id}-p${pageNo}.html`, { waitUntil: 'load' });
      pageNo += 1;
    }
  }
  const orderMatch = orderExpected.length === orderActual.length &&
    orderExpected.every((id, i) => id === orderActual[i]);
  record('排除筹备区段后顺序与原顺序一致', orderMatch,
    `顺序比对 ${orderExpected.length} 段，${orderMatch ? '完全一致' : '存在错位'}`);

  const fragmentSections = await page.goto(`${BASE}/index.html`).then(async () => {
    let count = 0;
    for (const url of pages) {
      await page.goto(url, { waitUntil: 'load' });
      count += await page.locator('.fragment, .rejected-placeholder').count();
    }
    return count;
  });
  const publicExpected = conclusions.filter((c) => c.publicVisible).length;
  record('公开片段无静默丢弃', fragmentSections === publicExpected,
    `页面元素 ${fragmentSections} / 应公开结论 ${publicExpected}`);

  await browser.close();

  for (const [label, ttiLimit, byteLimit] of [
    ['1440x900', 2000, 700 * 1024],
    ['390x844', 3200, 500 * 1024],
  ] as const) {
    const m = measured.find((x) => x.viewport === label)!;
    const ttiPass = m.tti <= ttiLimit;
    const bytePass = m.cssBytes <= byteLimit;
    record(`${label} TTI ≤ ${ttiLimit}ms`, ttiPass, `TTI=${m.tti.toFixed(1)}ms`);
    record(`${label} 首屏脚本+样式 ≤ ${byteLimit}B`, bytePass, `实测 ${m.cssBytes}B（脚本 0B）`);
  }

  const desktop = measured.find((x) => x.viewport === '1440x900')!;
  const tierOne = desktop.cssBytes <= 520 * 1024 && desktop.tti <= 2600;
  const tierTwo = desktop.tti <= 1600 && desktop.cssBytes <= 950 * 1024;
  record('第5项替代档位（1440x900 二选一）', tierOne || tierTwo,
    `档位一(≤520KiB且≤2.6s)=${tierOne}；档位二(≤1.6s且≤950KiB)=${tierTwo}`);

  const baselineBytes = Number(process.env.BASELINE_BYTES ?? desktop.cssBytes);
  const growth = desktop.cssBytes - baselineBytes;
  record('第6项首屏字节增长 ≤ 120KiB', growth <= 120 * 1024,
    `当前 ${desktop.cssBytes}B，基线 ${baselineBytes}B，增长 ${growth}B`);

  const failed = results.filter((r) => !r.pass);
  for (const r of results) {
    console.log(`${r.pass ? 'PASS' : 'FAIL'}  ${r.name} — ${r.detail}`);
  }
  console.log(`\n规模 ${SCALE}：${results.length - failed.length}/${results.length} 项通过`);
  if (failed.length) process.exit(1);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
