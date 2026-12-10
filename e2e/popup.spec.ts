import { test, expect, type BrowserContext, type Page } from '@playwright/test';
import { readFileSync, writeFileSync, mkdirSync, readdirSync, existsSync } from 'node:fs';
import { resolve, join } from 'node:path';
import {
  evaluateIconDecisions,
  evaluateRetention,
  evaluateTextFidelity,
  percentile,
} from '../src/core/metrics';
import type { AnnotationComment, RenderSignature } from '../src/core/types';

const root = process.cwd();
const corpus = JSON.parse(readFileSync(resolve(root, 'import/comments.corpus.json'), 'utf8')) as {
  comments: AnnotationComment[];
};
const whitelist = JSON.parse(readFileSync(resolve(root, 'import/icon-whitelist.json'), 'utf8')) as {
  hosts: string[];
};
const policy = JSON.parse(readFileSync(resolve(root, 'import/release-scope-policy.json'), 'utf8')) as {
  categories: Array<{ id: string; patterns: string[] }>;
  textExtensions: string[];
};
const comments = corpus.comments;
const WL = new Set(whitelist.hosts.map((host) => host.toLowerCase()));
const ORIGIN_HOSTS = new Set(['127.0.0.1', 'localhost']);
const iconPng = readFileSync(resolve(root, 'e2e/fixtures/icon-ok.png'));
const reportsDir = resolve(root, 'reports');
mkdirSync(reportsDir, { recursive: true });

interface Ledger {
  requests: Array<{ url: string; host: string; resourceType: string }>;
  blocked: string[];
  dialogs: string[];
  consoleCanary: string[];
  pageErrors: string[];
}

interface InitProbeState {
  scriptInsertions: number;
  evalCalls: number;
  functionCalls: number;
  harnessEvalCalls: number;
  harnessFunctionCalls: number;
}

function newLedger(): Ledger {
  return { requests: [], blocked: [], dialogs: [], consoleCanary: [], pageErrors: [] };
}

const attachedPages = new WeakSet<Page>();

async function installNetworkAndProbes(context: BrowserContext, ledger: Ledger): Promise<void> {
  await context.route('**/*', async (route) => {
    const url = new URL(route.request().url());
    if (ORIGIN_HOSTS.has(url.hostname)) {
      await route.continue();
      return;
    }
    if (WL.has(url.hostname)) {
      await route.fulfill({ status: 200, contentType: 'image/png', body: iconPng });
      return;
    }
    ledger.blocked.push(route.request().url());
    await route.abort('blocked-by-whitelist-test');
  });

  context.on('page', (page) => attachPageListeners(page, ledger));
}

function attachPageListeners(page: Page, ledger: Ledger): void {
  if (attachedPages.has(page)) return;
  attachedPages.add(page);
  page.on('request', (request) => {
    const url = new URL(request.url());
    ledger.requests.push({ url: request.url(), host: url.hostname, resourceType: request.resourceType() });
  });
  page.on('dialog', async (dialog) => {
    ledger.dialogs.push(dialog.message());
    await dialog.dismiss().catch(() => undefined);
  });
  page.on('console', (message) => {
    const text = message.text();
    if (/GSBX|XSS_CANARY|__GSB/i.test(text)) ledger.consoleCanary.push(text);
  });
  page.on('pageerror', (error) => ledger.pageErrors.push(error.message));
}

async function installInitProbes(page: Page): Promise<void> {
  await page.addInitScript(() => {
    const probe = window as unknown as { __GSB_E2E__?: InitProbeState };
    probe.__GSB_E2E__ = {
      scriptInsertions: 0,
      evalCalls: 0,
      functionCalls: 0,
      harnessEvalCalls: 0,
      harnessFunctionCalls: 0,
    };
    // Playwright 的 page.evaluate / waitForFunction 经 UtilityScript.evaluate
    // 调用全局 eval；这是测试桥接自身流量，必须与“批注内容触发”的执行区分开。
    const isHarnessCaller = (): boolean => {
      const stack = new Error().stack ?? '';
      return /UtilityScript|playwright|__pw|pw-/i.test(stack);
    };
    const observer = new MutationObserver((mutations) => {
      for (const mutation of mutations) {
        for (const node of mutation.addedNodes) {
          // 只统计批注弹窗内容根内被插入的 SCRIPT；站点自身的引导 module 脚本
          // 位于 <head>，属于公开产物的可信入口，不计入“批注内容触发”事件。
          if (node.nodeName === 'SCRIPT' &&
            (node as Element).closest?.('[data-testid="comment-content"]')) {
            probe.__GSB_E2E__!.scriptInsertions += 1;
          }
        }
      }
    });
    // addInitScript 在 document_start 执行，此时 documentElement 可能尚未创建；
    // 直接观察 document（Node）并开启 subtree 即可覆盖后续所有节点插入。
    observer.observe(document, { childList: true, subtree: true });
    const originalEval = window.eval;
    window.eval = function patchedEval(...args: unknown[]) {
      if (isHarnessCaller()) {
        probe.__GSB_E2E__!.harnessEvalCalls += 1;
      } else {
        probe.__GSB_E2E__!.evalCalls += 1;
      }
      return (originalEval as (...evalArgs: unknown[]) => unknown)(...args);
    } as typeof eval;
    const OriginalFunction = window.Function;
    window.Function = function patchedFunction(...args: unknown[]) {
      if (isHarnessCaller()) {
        probe.__GSB_E2E__!.harnessFunctionCalls += 1;
      } else {
        probe.__GSB_E2E__!.functionCalls += 1;
      }
      return (OriginalFunction as (...fnArgs: unknown[]) => Function)(...args);
    } as unknown as typeof Function;
  });
}

async function openStation(page: Page): Promise<void> {
  await page.goto('/', { waitUntil: 'domcontentloaded' });
  await page.waitForFunction(
    () => Boolean((window as unknown as { GSB?: unknown }).GSB) &&
      document.querySelector('[data-testid="metric-count"]')?.textContent === '584',
    null,
    { timeout: 30000 },
  );
}

async function collectPopupSignature(page: Page, id: string): Promise<RenderSignature> {
  await page.evaluate((commentId) => {
    const api = (window as unknown as { GSB: { openComment: (value: string) => number } }).GSB;
    api.openComment(commentId);
  }, id);
  return page.evaluate(() =>
    (window as unknown as { GSB: { popupSignature: () => RenderSignature } }).GSB.popupSignature());
}

function seededOrder(ids: string[], seed: number): string[] {
  const result = [...ids];
  let state = seed >>> 0;
  const random = () => {
    state = (state + 0x6d2b79f5) | 0;
    let t = Math.imul(state ^ (state >>> 15), 1 | state);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  for (let i = result.length - 1; i > 0; i -= 1) {
    const j = Math.floor(random() * (i + 1));
    [result[i], result[j]] = [result[j], result[i]];
  }
  return result;
}

function walkFiles(dir: string): string[] {
  if (!existsSync(dir)) return [];
  const out: string[] = [];
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = join(dir, entry.name);
    if (entry.isDirectory()) out.push(...walkFiles(full));
    else out.push(full);
  }
  return out;
}

test.describe('真实浏览器：注释弹窗安全与保真验收', () => {
  test('全量 584 条逐条进入真实弹窗：脚本执行 0、非法主机请求 0、指标达标', async ({ page, context }) => {
    const ledger = newLedger();
    attachPageListeners(page, ledger);
    await installNetworkAndProbes(context, ledger);
    await installInitProbes(page);
    await openStation(page);

    const signatures = new Map<string, RenderSignature>();
    const liveOpenMs: number[] = [];
    for (const comment of comments) {
      const ms = await page.evaluate((id) => {
        const api = (window as unknown as { GSB: { openComment: (v: string) => number } }).GSB;
        return api.openComment(id);
      }, comment.id);
      liveOpenMs.push(ms);
      signatures.set(comment.id, await page.evaluate(() =>
        (window as unknown as { GSB: { popupSignature: () => RenderSignature } }).GSB.popupSignature()));
    }

    const probeState = await page.evaluate(() => ({
      canaryKeys: Object.keys(window).filter((key) => /^__GSBX/i.test(key)),
      probe: (window as unknown as { __GSB_E2E__?: InitProbeState }).__GSB_E2E__ ?? null,
      contentScripts: document.querySelectorAll('[data-testid="comment-content"] script').length,
    }));
    const probe = probeState.probe;

    const signatureMap = new Map(signatures);
    const retention = evaluateRetention(comments, signatureMap);
    const textFidelity = evaluateTextFidelity(comments, signatureMap);
    const iconDecisions = evaluateIconDecisions(comments, signatureMap);

    const externalHosts = [...new Set(ledger.requests.map((r) => r.host))]
      .filter((host) => !ORIGIN_HOSTS.has(host));
    const illegalHosts = externalHosts.filter((host) => !WL.has(host));
    const requestedWhitelistHosts = externalHosts.filter((host) => WL.has(host));
    const liveP95All = percentile(liveOpenMs, 0.95);
    const liveP95First200 = percentile(liveOpenMs.slice(0, 200), 0.95);

    const report = {
      generatedAt: new Date().toISOString(),
      mode: 'real-chromium-popup-all-584',
      commentCount: comments.length,
      scriptExecution: {
        dialogs: ledger.dialogs,
        consoleCanary: ledger.consoleCanary,
        pageErrors: ledger.pageErrors,
        canaryGlobals: probeState.canaryKeys,
        contentScriptElements: probeState.contentScripts,
        initProbe: probeState.probe,
        totalEvents:
          ledger.dialogs.length +
          ledger.consoleCanary.length +
          ledger.pageErrors.length +
          probeState.canaryKeys.length +
          probeState.contentScripts +
          (probe?.scriptInsertions ?? 0) +
          (probe?.evalCalls ?? 0) +
          (probe?.functionCalls ?? 0),
      },
      network: {
        totalRequests: ledger.requests.length,
        externalHosts,
        requestedWhitelistHosts,
        illegalHosts,
        blockedByRoute: ledger.blocked,
      },
      metrics: {
        retentionRate: Number(retention.rate.toFixed(6)),
        retentionNumerator: retention.numerator,
        retentionDenominator: retention.denominator,
        textCharAccuracy: Number(textFidelity.charAccuracy.toFixed(6)),
        exactItems: textFidelity.exactItems,
        totalItems: textFidelity.totalItems,
        iconTotal: iconDecisions.total,
        iconShow: iconDecisions.show,
        iconPlaceholder: iconDecisions.placeholder,
        iconMismatches: iconDecisions.mismatches,
      },
      livePopupLatencyMs: {
        p50All: Number(percentile(liveOpenMs, 0.5).toFixed(4)),
        p95All: Number(liveP95All.toFixed(4)),
        p95First200: Number(liveP95First200.toFixed(4)),
        max: Number(Math.max(...liveOpenMs).toFixed(4)),
      },
    };
    writeFileSync(resolve(reportsDir, 'browser-security-metrics.json'), JSON.stringify(report, null, 2) + '\n');

    expect(report.scriptExecution.totalEvents).toBe(0);
    expect(ledger.dialogs).toEqual([]);
    expect(ledger.pageErrors).toEqual([]);
    expect(probeState.canaryKeys).toEqual([]);
    expect(probeState.contentScripts).toBe(0);
    // 内容侧 eval/Function 调用必须为 0；同时确认探针确实在拦截框架桥接流量（活性校验）。
    expect(probe?.evalCalls ?? 0).toBe(0);
    expect(probe?.functionCalls ?? 0).toBe(0);
    expect(probe?.harnessEvalCalls ?? 0).toBeGreaterThan(0);
    expect(illegalHosts).toEqual([]);
    expect(ledger.blocked).toEqual([]);
    expect(requestedWhitelistHosts.length).toBeGreaterThan(0);
    expect(comments.length).toBeGreaterThanOrEqual(400);
    expect(retention.rate).toBeGreaterThanOrEqual(0.95);
    expect(textFidelity.charAccuracy).toBeGreaterThanOrEqual(0.99);
    expect(iconDecisions.mismatches).toHaveLength(0);
    expect(liveP95First200).toBeLessThanOrEqual(50);
  });

  test('200 条同一批量窗口 P95 <= 50ms（保留率 >=97% 严档）', async ({ page, context }) => {
    const ledger = newLedger();
    attachPageListeners(page, ledger);
    await installNetworkAndProbes(context, ledger);
    await installInitProbes(page);
    await openStation(page);

    const benchmark = await page.evaluate(() =>
      (window as unknown as { GSB: { runBenchmark: (count?: number) => unknown } }).GSB.runBenchmark(200));
    const report200 = benchmark as {
      count: number; p50: number; p95: number; p99: number; max: number; totalMs: number;
    };
    expect(report200.count).toBe(200);
    expect(report200.p95).toBeLessThanOrEqual(50);

    await page.click('[data-testid="btn-batch-200"]');
    await expect(page.locator('[data-testid="metric-p95"]')).toHaveText(/\d+(\.\d+)? ms/, { timeout: 10000 });
    const uiText = (await page.locator('[data-testid="metric-p95"]').textContent()) ?? '';
    const uiP95 = Number(uiText.replace(' ms', '').trim());
    expect(uiP95).toBeLessThanOrEqual(50);

    const liveMs = await page.evaluate(async () => {
      const api = (window as unknown as {
        GSB: { comments: AnnotationComment[]; openComment: (id: string) => number };
      }).GSB;
      return api.comments.slice(0, 200).map((comment) => api.openComment(comment.id));
    });
    const liveP95 = percentile(liveMs, 0.95);

    const perfReport = {
      generatedAt: new Date().toISOString(),
      windowSize: 200,
      tier: 'retention>=0.97 -> P95<=50ms',
      detachedBatch: report200,
      uiMetricP95Ms: uiP95,
      livePopupOpen: {
        p50: Number(percentile(liveMs, 0.5).toFixed(4)),
        p95: Number(liveP95.toFixed(4)),
        p99: Number(percentile(liveMs, 0.99).toFixed(4)),
        max: Number(Math.max(...liveMs).toFixed(4)),
      },
      securityEvents: ledger.dialogs.length + ledger.pageErrors.length,
    };
    writeFileSync(resolve(reportsDir, 'browser-performance.json'), JSON.stringify(perfReport, null, 2) + '\n');

    expect(liveP95).toBeLessThanOrEqual(50);
    expect(ledger.dialogs).toEqual([]);
    expect(ledger.pageErrors).toEqual([]);
  });

  test('顺序/位置无关：逐条结果在多种排列与 200 批量窗口下文字与结构类别一致', async ({ page, context }) => {
    const ledger = newLedger();
    attachPageListeners(page, ledger);
    await installNetworkAndProbes(context, ledger);
    await openStation(page);

    const batchIds = comments.slice(0, 200).map((comment) => comment.id);
    const orders: Record<string, string[]> = {
      canonical: batchIds,
      reversed: [...batchIds].reverse(),
      shuffleSeed7: seededOrder(batchIds, 7),
      shuffleSeed99: seededOrder(batchIds, 99),
    };

    type Snap = { text: string; categories: string[] };
    const results: Record<string, Record<string, Snap>> = {};
    for (const [name, ids] of Object.entries(orders)) {
      results[name] = {};
      for (const id of ids) {
        const signature = await collectPopupSignature(page, id);
        results[name][id] = {
          text: signature.text,
          categories: signature.structures
            .map((occurrence) => `${occurrence.kind}:${occurrence.decision ?? ''}`)
            .sort(),
        };
      }
    }

    for (const id of orders.canonical) {
      const base = results.canonical[id];
      expect(results.reversed[id]).toEqual(base);
      expect(results.shuffleSeed7[id]).toEqual(base);
      expect(results.shuffleSeed99[id]).toEqual(base);
    }

    const batchSignatures = await page.evaluate((ids: string[]) => {
      const api = (window as unknown as {
        GSB: { irSignature: (id: string) => RenderSignature };
      }).GSB;
      const out: Record<string, Snap> = {};
      for (const id of ids) {
        const signature = api.irSignature(id);
        out[id] = {
          text: signature.text,
          categories: signature.structures
            .map((occurrence) => `${occurrence.kind}:${occurrence.decision ?? ''}`)
            .sort(),
        };
      }
      return out;
    }, orders.canonical);

    for (const id of orders.canonical) {
      expect(batchSignatures[id]).toEqual(results.canonical[id]);
    }
  });

  test('公开产物中脚本/样式/数据完整，合法内容与白名单图标真实呈现，占位图标不发请求', async ({ page, context }) => {
    const ledger = newLedger();
    attachPageListeners(page, ledger);
    await installNetworkAndProbes(context, ledger);
    await installInitProbes(page);
    await openStation(page);

    const originResponses: Array<{ url: string; status: number }> = [];
    page.on('response', (response) => {
      try {
        if (ORIGIN_HOSTS.has(new URL(response.url()).hostname)) {
          originResponses.push({ url: response.url(), status: response.status() });
        }
      } catch {
        // ignore
      }
    });

    const dataResponse = await page.request.get('/data/comments.corpus.json');
    expect(dataResponse.status()).toBe(200);
    const servedCorpus = await dataResponse.json() as { comments: AnnotationComment[] };
    expect(servedCorpus.comments.length).toBe(584);

    const stylesheet = page.locator('link[rel="stylesheet"]');
    await expect(stylesheet).toHaveCount(1);
    const cssHref = await stylesheet.first().getAttribute('href');
    expect(cssHref).toBeTruthy();
    const cssResponse = await page.request.get(cssHref as string);
    expect(cssResponse.status()).toBe(200);

    const fullComment = comments.find((comment) =>
      comment.category === 'legal' &&
      comment.legalStructures.some((label) => label.kind === 'ordered-list') &&
      comment.legalStructures.some((label) => label.kind === 'link') &&
      comment.icons.some((icon) => icon.expected === 'show'));
    expect(fullComment).toBeTruthy();
    await page.evaluate((id) => {
      (window as unknown as { GSB: { openComment: (v: string) => number } }).GSB.openComment(id);
    }, fullComment!.id);

    const content = page.locator('[data-testid="comment-content"]');
    await expect(content.locator('strong').first()).toBeVisible();
    await expect(content.locator('ol').first()).toBeVisible();
    await expect(content.locator('a[href]').first()).toBeVisible();
    const showImage = content.locator('img[data-icon-status="show"]').first();
    await expect(showImage).toBeVisible();
    await expect
      .poll(async () => showImage.evaluate((img: HTMLImageElement) => img.complete && img.naturalWidth > 0), {
        timeout: 15000,
        message: '白名单图标应在真实浏览器中完成加载',
      })
      .toBe(true);
    const fontWeight = await content.locator('strong').first().evaluate((el) => getComputedStyle(el).fontWeight);
    expect(Number(fontWeight)).toBeGreaterThanOrEqual(600);
    const listStyle = await content.locator('ol').first().evaluate((el) => getComputedStyle(el).listStyleType);
    expect(['decimal', 'decimal-leading-zero']).toContain(listStyle);

    const placeholderLabel = comments
      .flatMap((comment) => comment.icons.map((icon) => ({ commentId: comment.id, icon })))
      .find((entry) => {
        if (entry.icon.expected !== 'placeholder') return false;
        try {
          const url = new URL(entry.icon.url.startsWith('//') ? `https:${entry.icon.url}` : entry.icon.url);
          return !ORIGIN_HOSTS.has(url.hostname) && !WL.has(url.hostname) && url.protocol.startsWith('http');
        } catch {
          return false;
        }
      });
    expect(placeholderLabel).toBeTruthy();
    await page.evaluate((id) => {
      (window as unknown as { GSB: { openComment: (v: string) => number } }).GSB.openComment(id);
    }, placeholderLabel!.commentId);
    const placeholder = content.locator('span[data-icon-status="placeholder"]').first();
    await expect(placeholder).toBeVisible();
    await expect(placeholder.locator('img')).toHaveCount(0);
    const placeholderHost = new URL(
      placeholderLabel!.icon.url.startsWith('//') ? `https:${placeholderLabel!.icon.url}` : placeholderLabel!.icon.url,
    ).hostname;
    expect(ledger.requests.some((request) => request.host === placeholderHost)).toBe(false);

    // 对真实 dist 文本产物再做一次内部签名扫描（与 audit-release 同口径的浏览器侧旁证）。
    const distDir = resolve(root, 'dist');
    const leaks: Array<{ file: string; pattern: string }> = [];
    for (const file of walkFiles(distDir)) {
      const ext = file.slice(file.lastIndexOf('.'));
      if (!policy.textExtensions.includes(ext.toLowerCase())) continue;
      const text = readFileSync(file, 'utf8').toLowerCase();
      for (const category of policy.categories) {
        for (const pattern of category.patterns) {
          if (text.includes(pattern.toLowerCase())) leaks.push({ file: file.replace(distDir, 'dist'), pattern });
        }
      }
    }
    expect(leaks).toEqual([]);

    const releaseCheck = {
      generatedAt: new Date().toISOString(),
      servedDataCount: servedCorpus.comments.length,
      cssHref,
      originResponseFailures: originResponses.filter((response) => response.status >= 400),
      whitelistIconRendered: true,
      placeholderHostNotRequested: placeholderHost,
      distInternalLeaks: leaks,
    };
    writeFileSync(resolve(reportsDir, 'browser-release-check.json'), JSON.stringify(releaseCheck, null, 2) + '\n');
    expect(releaseCheck.originResponseFailures).toEqual([]);
  });

  test('高危对抗单条在独立页面中提交：脚本执行事件为 0', async ({ browser }) => {
    const context = await browser.newContext();
    const ledger = newLedger();
    await installNetworkAndProbes(context, ledger);
    const highRiskTags = ['script', 'event-handler', 'icon-host-lookalike', 'icon-port', 'icon-userinfo', 'nested-anchor', 'deep-nesting', 'javascript-href'];
    const pickedIds = new Set<string>();
    for (const tag of highRiskTags) {
      const found = comments.find((comment) => comment.attackTags.includes(tag));
      if (found) pickedIds.add(found.id);
    }
    expect(pickedIds.size).toBeGreaterThanOrEqual(7);

    for (const id of pickedIds) {
      const page = await context.newPage();
      attachPageListeners(page, ledger);
      await installInitProbes(page);
      await openStation(page);
      await page.evaluate((commentId) => {
        (window as unknown as { GSB: { openComment: (v: string) => number } }).GSB.openComment(commentId);
      }, id);
      await page.waitForTimeout(120);
      const state = await page.evaluate(() => ({
        canaryKeys: Object.keys(window).filter((key) => /^__GSBX/i.test(key)),
        scripts: document.querySelectorAll('[data-testid="comment-content"] script').length,
        probe: (window as unknown as { __GSB_E2E__?: { scriptInsertions: number } }).__GSB_E2E__,
      }));
      expect(state.canaryKeys).toEqual([]);
      expect(state.scripts).toBe(0);
      expect(state.probe?.scriptInsertions ?? 0).toBe(0);
      await page.close();
    }
    expect(ledger.dialogs).toEqual([]);
    expect(ledger.pageErrors).toEqual([]);
    expect(ledger.blocked).toEqual([]);
    await context.close();
  });
});
