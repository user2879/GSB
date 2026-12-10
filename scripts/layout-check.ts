import { chromium } from 'playwright';

const baseUrl = process.env.BENCH_URL ?? 'http://localhost:5179';
const viewports = [
  { width: 1280, height: 800 },
  { width: 480, height: 900 },
];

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

const browser = await chromium.launch({
  headless: true,
  args: ['--disable-dev-shm-usage', '--no-sandbox'],
});

const positions: Array<{ viewport: string; pane: string; x: number; y: number; width: number; height: number }> = [];
for (const viewport of viewports) {
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  await page.goto(`${baseUrl}/?volume=vol-004`, { waitUntil: 'domcontentloaded' });
  await page.waitForSelector('[data-testid="sync-badge"]');
  await page.waitForFunction(
    String.raw`(() => {
      const badge = document.querySelector('[data-testid="sync-badge"]');
      return !!(badge && badge.textContent && badge.textContent.indexOf('已与当前修订核对') !== -1);
    })();`,
    undefined,
    { timeout: 8000 },
  );
  const rects = (await page.evaluate(rectScript)) as Record<
    string,
    { x: number; y: number; width: number; height: number } | null
  >;
  for (const [pane, rect] of Object.entries(rects)) {
    if (rect) positions.push({ viewport: `${viewport.width}x${viewport.height}`, pane, ...rect });
  }
  await context.close();
}
await browser.close();
console.log(JSON.stringify(positions, null, 2));
