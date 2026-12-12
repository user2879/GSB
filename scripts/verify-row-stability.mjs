import { existsSync, writeFileSync } from 'node:fs';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright-core';

process.env.GROTTO_SERVE_LIBRARY = '1';
const { createStaticServer } = await import('./serve.mjs');
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const chromePath = process.env.CHROME_PATH ?? '/home/zsl/.cache/ms-playwright/chromium-1255/chrome-linux64/chrome';
const libDir = '/home/zsl/.feedback/runtime-home/99fe3cb47e717a82f0c2358d463eee923918e6eb0682c38bd00b69681dad41ef/.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu';
if (existsSync(libDir)) process.env.LD_LIBRARY_PATH = `${libDir}${process.env.LD_LIBRARY_PATH ? `:${process.env.LD_LIBRARY_PATH}` : ''}`;

const VIEWPORTS = [
  { name: 'desktop-1440x900', width: 1440, height: 900 },
  { name: 'mobile-390x844', width: 390, height: 844 }
];
const SAMPLE_IDS = ['TJ-0001', 'TJ-0003', 'TJ-0004', 'TJ-0006', 'TJ-0030', 'TJ-0560'];

const server = createStaticServer();
await new Promise((listen) => server.listen(0, '127.0.0.1', listen));
const baseUrl = `http://127.0.0.1:${server.address().port}/`;
const browser = await chromium.launch({
  headless: true,
  executablePath: chromePath,
  args: ['--no-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--no-proxy-server']
});

const results = [];
const popups = [];
try {
  for (const viewport of VIEWPORTS) {
    const context = await browser.newContext({ viewport, locale: 'zh-CN', timezoneId: 'Asia/Shanghai', hasTouch: viewport.width === 390 });
    const page = await context.newPage();
    page.on('popup', (popup) => popups.push({ viewport: viewport.name, url: popup.url() }));
    await page.goto(baseUrl, { waitUntil: 'load' });
    await page.waitForSelector('[data-testid=inscription-card]', { timeout: 15000 });

    for (const id of SAMPLE_IDS) {
      await page.fill('[data-testid=search-input]', id);
      const card = page.locator(`[data-testid=inscription-card][data-inscription-id="${id}"]`);
      await card.waitFor({ state: 'visible', timeout: 5000 });
      const toggle = card.locator('[data-testid=preview-toggle]');
      await toggle.evaluate((element) => element.scrollIntoView({ block: 'center', behavior: 'instant' }));
      await page.waitForTimeout(80);
      const beforeToggle = await toggle.boundingBox();
      const beforeHeader = await card.locator('.card-top').boundingBox();
      await toggle.click();
      const decision = await card.getAttribute('data-preview-decision');
      const testId = decision === 'allowed' ? 'preview-allowed' : decision === 'restricted' ? 'preview-restricted' : 'preview-absent';
      await card.locator(`[data-testid=${testId}]`).waitFor({ state: 'visible', timeout: 2000 });
      await page.waitForTimeout(120);
      const afterToggle = await toggle.boundingBox();
      const afterHeader = await card.locator('.card-top').boundingBox();
      const afterToggleBottom = afterToggle ? afterToggle.y + afterToggle.height : null;
      const withinViewport = Boolean(
        afterToggle && afterToggle.y >= 0 && afterToggleBottom !== null && afterToggleBottom <= viewport.height
      );
      const toggleDeltaY = Math.abs((afterToggle?.y ?? 0) - (beforeToggle?.y ?? 0));
      const headerDeltaY = Math.abs((afterHeader?.y ?? 0) - (beforeHeader?.y ?? 0));
      results.push({
        viewport: viewport.name,
        id,
        decision,
        toggleDeltaY: Number(toggleDeltaY.toFixed(2)),
        headerDeltaY: Number(headerDeltaY.toFixed(2)),
        afterToggleY: afterToggle?.y ?? null,
        afterToggleBottom,
        withinViewport: Boolean(withinViewport),
        passed: toggleDeltaY <= 1 && headerDeltaY <= 1 && withinViewport && page.url() === baseUrl
      });
      await toggle.click();
      await card.locator(`[data-testid=${testId}]`).waitFor({ state: 'detached', timeout: 2000 });
    }

    await page.fill('[data-testid=search-input]', '');
    await page.click('[data-testid=reset-filters]');
    await page.locator('[data-testid=pagination] button.page-button', { hasText: '28' }).click();
    const lastPageId = 'TJ-0541';
    const lastCard = page.locator(`[data-testid=inscription-card][data-inscription-id="${lastPageId}"]`);
    await lastCard.waitFor({ state: 'visible', timeout: 5000 });
    const lastToggle = lastCard.locator('[data-testid=preview-toggle]');
    await lastToggle.evaluate((element) => element.scrollIntoView({ block: 'center', behavior: 'instant' }));
    await page.waitForTimeout(80);
    const before = await lastToggle.boundingBox();
    await lastToggle.click();
    await lastCard.locator('[data-testid=preview-allowed]').waitFor({ state: 'visible', timeout: 2000 });
    await page.waitForTimeout(120);
    const after = await lastToggle.boundingBox();
    const afterBottom = after ? after.y + after.height : null;
    results.push({
      viewport: viewport.name,
      id: lastPageId,
      decision: 'allowed-last-page',
      toggleDeltaY: Number(Math.abs((after?.y ?? 0) - (before?.y ?? 0)).toFixed(2)),
      headerDeltaY: 0,
      afterToggleY: after?.y ?? null,
      afterToggleBottom: afterBottom,
      withinViewport: Boolean(after && after.y >= 0 && afterBottom !== null && afterBottom <= viewport.height),
      passed: Math.abs((after?.y ?? 0) - (before?.y ?? 0)) <= 1 &&
        Boolean(after && after.y >= 0 && afterBottom !== null && afterBottom <= viewport.height) &&
        page.url() === baseUrl
    });
    await context.close();
  }
} finally {
  await browser.close();
  await new Promise((close) => server.close(close));
}

const passed = results.every((result) => result.passed) && popups.length === 0;
const report = { generatedAt: new Date().toISOString(), passed, popups, results };
writeFileSync(resolve(root, 'reports', 'row-stability.json'), `${JSON.stringify(report, null, 2)}\n`);
console.log(JSON.stringify({ passed, checked: results.length, failed: results.filter((result) => !result.passed), popups }, null, 2));
if (!passed) process.exit(1);
