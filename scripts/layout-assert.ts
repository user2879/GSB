import { chromium, type Page } from 'playwright';

const baseUrl = process.env.BENCH_URL ?? 'http://localhost:5179';

const rectScript = String.raw`
(() => {
  const pick = (selector) => {
    const node = document.querySelector(selector);
    const rect = node && node.getBoundingClientRect();
    return rect ? { x: rect.x, y: rect.y, width: rect.width, height: rect.height } : null;
  };
  return {
    list: pick('[data-testid="list-pane"]'),
    image: pick('[data-testid="image-pane"]'),
    transcript: pick('[data-testid="transcript-panel"]'),
  };
})();
`;

const syncedScript = String.raw`
(() => {
  const badge = document.querySelector('[data-testid="sync-badge"]');
  return !!(badge && badge.textContent && badge.textContent.indexOf('已与当前修订核对') !== -1);
})();
`;

type Rect = { x: number; y: number; width: number; height: number };
type RectMap = Record<string, Rect | null>;

async function publishRevision(volumeId: string, kind: 'transcripts' | 'pages'): Promise<void> {
  await fetch(
    `${baseUrl}/api/bench/volumes/${encodeURIComponent(volumeId)}/publish`,
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ kind }),
    },
  );
}

async function toggleVisibility(page: Page, hiddenMs: number): Promise<void> {
  await page.evaluate(
    String.raw`
(() => {
  const ms = ${hiddenMs};
  Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' });
  document.dispatchEvent(new Event('visibilitychange'));
  setTimeout(() => {
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'visible' });
    document.dispatchEvent(new Event('visibilitychange'));
  }, ms);
})();
`,
  );
  await page.waitForTimeout(hiddenMs + 50);
  await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
}

export interface LayoutSample {
  viewport: string;
  maxShift: number;
  paneDetails: Array<{ pane: string; dx: number; dy: number }>;
}

export async function sampleLayouts(volumeId: string): Promise<LayoutSample[]> {
  const browser = await chromium.launch({
    headless: true,
    args: ['--disable-dev-shm-usage', '--no-sandbox'],
  });
  const samples: LayoutSample[] = [];
  try {
    for (const viewport of [
      { width: 1280, height: 800 },
      { width: 480, height: 900 },
    ]) {
      const context = await browser.newContext({ viewport });
      const page = await context.newPage();
      await page.goto(`${baseUrl}/?volume=${encodeURIComponent(volumeId)}`, {
        waitUntil: 'domcontentloaded',
      });
      await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
      const before = (await page.evaluate(rectScript)) as RectMap;
      await publishRevision(volumeId, 'pages');
      await toggleVisibility(page, 300);
      const after = (await page.evaluate(rectScript)) as RectMap;
      const paneDetails: LayoutSample['paneDetails'] = [];
      let maxShift = 0;
      for (const pane of Object.keys(before)) {
        const left = before[pane];
        const right = after[pane];
        if (!left || !right) continue;
        const dx = Math.abs(right.x - left.x);
        const dy = Math.abs(right.y - left.y);
        maxShift = Math.max(maxShift, dx, dy);
        paneDetails.push({ pane, dx, dy });
      }
      samples.push({ viewport: `${viewport.width}x${viewport.height}`, maxShift, paneDetails });
      await context.close();
    }
  } finally {
    await browser.close();
  }
  return samples;
}

export function assertPanelAlignment(samples: LayoutSample[]): Array<{ name: string; ok: boolean; detail: string }> {
  return samples.map((sample) => ({
    name: `面板相对位置偏差 ≤2px（${sample.viewport}）`,
    ok: sample.maxShift <= 2,
    detail:
      `最大偏移 ${sample.maxShift.toFixed(2)}px；` +
      sample.paneDetails.map((item) => `${item.pane} dx=${item.dx} dy=${item.dy}`).join('，'),
  }));
}
