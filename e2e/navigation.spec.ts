import { expect, test } from '@playwright/test';
import {
  TTI_LIMIT_MS,
  expectContentMatchesResource,
  instrument
} from './helpers';

for (const lang of ['ar', 'he']) {
  test(`next-page navigation (${lang}): stable within 300ms, post-stability CLS <= 0.01, interactive <= 2s`, async ({ page }) => {
    await instrument(page);
    await page.goto(`/?lang=${lang}`);
    await page.waitForSelector('.para .ptext');
    await page.waitForTimeout(300);

    await page.evaluate(() => {
      (window as any).__navT0 = performance.now();
    });
    await page.getByTestId('next-page').click();
    await page.waitForSelector('.para .ptext');
    await expectContentMatchesResource(page, lang, 'p2');
    const interactiveMs = await page.evaluate(() => performance.now() - (window as any).__navT0);
    await page.waitForTimeout(500);

    const shifts = await page.evaluate(() => (window as any).__clsLog.entries as { t: number; v: number }[]);
    const t0 = await page.evaluate(() => (window as any).__navT0);
    const lateShift = shifts.filter((s) => s.t > t0 + 300).reduce((sum, s) => sum + s.v, 0);
    console.log(`[${lang}] nav interactive=${interactiveMs.toFixed(0)}ms lateShift=${lateShift.toFixed(4)}`);

    expect(lateShift, `post-300ms CLS for ${lang}`).toBeLessThanOrEqual(0.01);
    expect(interactiveMs, `page interactive time for ${lang}`).toBeLessThanOrEqual(TTI_LIMIT_MS);
  });
}
