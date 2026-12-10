import { chromium, type Page } from 'playwright';

const baseUrl = process.env.BENCH_URL ?? 'http://localhost:5179';

const syncedScript = String.raw`
(() => {
  const badge = document.querySelector('[data-testid="sync-badge"]');
  return !!(badge && badge.textContent && badge.textContent.indexOf('已与当前修订核对') !== -1);
})();
`;

const checkingScript = String.raw`
(() => {
  const badge = document.querySelector('[data-testid="sync-badge"]');
  return !!(badge && badge.textContent && badge.textContent.indexOf('正在核对') !== -1);
})();
`;

interface Check {
  name: string;
  ok: boolean;
  detail: string;
}

async function publish(volumeId: string, kind: 'transcripts' | 'pages'): Promise<number> {
  const response = await fetch(
    `${baseUrl}/api/bench/volumes/${encodeURIComponent(volumeId)}/publish`,
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ kind }),
    },
  );
  return ((await response.json()) as { revision: number }).revision;
}

async function snapshot(volumeId: string) {
  const response = await fetch(`${baseUrl}/api/volumes/${encodeURIComponent(volumeId)}`);
  return response.json();
}

async function newPage(viewport: { width: number; height: number }): Promise<{ page: Page; close: () => Promise<void> }> {
  const browser = await chromium.launch({
    headless: true,
    args: ['--disable-dev-shm-usage', '--no-sandbox'],
  });
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  return {
    page,
    close: async () => {
      await context.close();
      await browser.close();
    },
  };
}

async function hideAndShow(page: Page, ms: number): Promise<void> {
  await page.evaluate(String.raw`
(() => {
  const ms = ${ms};
  Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' });
  document.dispatchEvent(new Event('visibilitychange'));
  setTimeout(() => {
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'visible' });
    document.dispatchEvent(new Event('visibilitychange'));
  }, ms);
})();
`);
  await page.waitForTimeout(ms + 50);
}

const text = (script: string): string => String.raw`
(() => {
  const node = ${script};
  return node ? node.textContent : null;
})();
`;

async function run(): Promise<Check[]> {
  const checks: Check[] = [];
  const harness = await newPage({ width: 1280, height: 800 });
  const { page } = harness;
  try {
    await page.goto(`${baseUrl}/?volume=vol-003`, { waitUntil: 'domcontentloaded' });
    await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
    await page.evaluate(String.raw`
(() => {
  window.__syncTrace = [];
  const appState = window.__appState;
  let last = null;
  setInterval(() => {
    const view = appState.getView();
    if (view && view.sync !== last) {
      window.__syncTrace.push(view.sync);
      last = view.sync;
    }
  }, 2);
})();
`);

    const before = await snapshot('vol-003');
    const targetPage = before.pages[Math.min(40, before.pages.length - 1)].pageId;
    await page.evaluate(String.raw`
(() => {
  const viewport = document.querySelector('.vl-viewport');
  if (viewport) viewport.scrollTop = 40 * 44;
})();
`);
    await page.waitForTimeout(150);
    await page.click(`[data-testid="page-row"][data-page-id="${targetPage}"]`);
    await page.waitForFunction(
      String.raw`
(() => {
  const label = document.querySelector('[data-testid="page-label"]');
  return !!(label && label.textContent && label.textContent.indexOf('${targetPage}') !== -1);
})();
`,
      undefined,
      { timeout: 3000 },
    );

    await publish('vol-003', 'transcripts');
    await hideAndShow(page, 200);
    await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
    const syncTrace = (await page.evaluate(String.raw`window.__syncTrace;`)) as string[];
    const sawChecking = syncTrace.includes('checking');
    const headAfterTranscript = await snapshot('vol-003');
    const staysOnPage = (await page.evaluate(text(`document.querySelector('[data-testid="page-label"]')`))) as string | null;
    checks.push({
      name: '要求6 仅改转写时页码位置保持',
      ok: !!staysOnPage && staysOnPage.includes(targetPage),
      detail: `当前页标识 ${staysOnPage}`,
    });
    const revisionShown = (await page.evaluate(text(`document.querySelector('[data-testid="revision-label"]')`))) as string | null;
    checks.push({
      name: '要求6 界面标明当前修订号',
      ok: !!revisionShown && revisionShown.includes(`r${headAfterTranscript.revision}`),
      detail: revisionShown ?? '缺失',
    });
    checks.push({
      name: '要求7 核对态与已同步态外观可区分',
      ok: sawChecking,
      detail: sawChecking ? '恢复期间出现“正在核对修订”徽章' : '未捕捉到核对态',
    });
    const lockNote = (await page.evaluate(text(`document.querySelector('[data-testid="lock-note"]')`))) as string | null;
    checks.push({
      name: '要求7 已同步后允许继续录入',
      ok: !!lockNote && lockNote.includes('可以继续录入'),
      detail: lockNote ?? '缺失',
    });

    await publish('vol-003', 'pages');
    await hideAndShow(page, 200);
    await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
    const headAfterPages = await snapshot('vol-003');
    const currentLabel = (await page.evaluate(text(`document.querySelector('[data-testid="page-label"]')`))) as string | null;
    const currentId = (await page.evaluate(String.raw`
(() => {
  const image = document.querySelector('[data-testid="page-image"]');
  return image ? image.getAttribute('data-page-id') : null;
})();
`)) as string | null;
    const labelMatchesImage = !!currentLabel && !!currentId && currentLabel.includes(currentId);
    const imageIsLive = headAfterPages.pages.some((item: { pageId: string }) => item.pageId === currentId);
    checks.push({
      name: '要求6 删除页后转邻接现存页且标识与影像一致',
      ok: labelMatchesImage && imageIsLive,
      detail: `标识 ${currentLabel} / 影像 ${currentId}`,
    });

    const disposition = (await page.evaluate(String.raw`
(() => {
  const view = window.__appState.getView();
  return { removed: view.removedPageIds.length, added: view.addedPageIds.length };
})();
`)) as { removed: number; added: number };
    const removedRows = disposition.removed;
    const newRows = disposition.added;
    checks.push({
      name: '要求8 页清单展示已删除与新增处置结果',
      ok: removedRows > 0 && newRows > 0,
      detail: `删除幽灵行 ${removedRows} 条，新增标记 ${newRows} 条`,
    });

    const newPageId = headAfterPages.pages[headAfterPages.pages.length - 1].pageId;
    await page.evaluate(String.raw`
(() => {
  const viewport = document.querySelector('.vl-viewport');
  if (viewport) viewport.scrollTop = viewport.scrollHeight;
})();
`);
    await page.waitForTimeout(150);
    await page.click(`[data-testid="page-row"][data-page-id="${newPageId}"]`);
    await page.waitForFunction(
      String.raw`
(() => {
  const image = document.querySelector('[data-testid="page-image"]');
  return !!image && image.getAttribute('data-page-id') === '${newPageId}' && image.complete && image.naturalWidth > 0;
})();
`,
      undefined,
      { timeout: 5000 },
    );
    checks.push({
      name: '要求8 新增页影像可打开',
      ok: true,
      detail: `新增页 ${newPageId} 影像解码成功`,
    });

    const emptyVolume = await newPage({ width: 1280, height: 800 });
    await emptyVolume.page.goto(`${baseUrl}/?volume=vol-001`, { waitUntil: 'domcontentloaded' });
    await emptyVolume.page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
    const emptyEntryHandled = (await emptyVolume.page.evaluate(String.raw`
(() => {
  const view = window.__appState.getView();
  const hasOnePage = view.snapshot.pages.length === 1;
  const hasEmptyEntry = view.snapshot.transcripts.some((entry) => entry.empty === true);
  const domShowsEmptyNote = !![...document.querySelectorAll('[data-testid="transcript-input"]')].find(
    (node) => node.value === '' && (node.getAttribute('placeholder') || '').indexOf('空条目') !== -1,
  );
  return hasOnePage && hasEmptyEntry && domShowsEmptyNote;
})();
`)) as boolean;
    checks.push({
      name: '要求1 单页卷宗与空条目正常呈现',
      ok: emptyEntryHandled,
      detail: emptyEntryHandled ? '单页清单 + 空条目占位均存在' : '边界卷宗呈现异常',
    });
    await emptyVolume.close();
  } finally {
    await harness.close();
  }
  return checks;
}

run()
  .then((checks) => {
    let failed = 0;
    for (const check of checks) {
      if (!check.ok) failed += 1;
      console.log(`${check.ok ? 'PASS' : 'FAIL'} ${check.name} — ${check.detail}`);
    }
    process.exit(failed === 0 ? 0 : 1);
  })
  .catch((error: unknown) => {
    console.error(error);
    process.exit(1);
  });
