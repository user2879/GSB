import { expect, test } from '@playwright/test';
import {
  CLS_LIMIT,
  expectContentMatchesResource,
  instrument
} from './helpers';

async function clsScore(page: import('@playwright/test').Page): Promise<number> {
  return page.evaluate(() => (window as any).__clsLog.score);
}

test('in-page language and view switching keeps content consistent and CLS <= 0.05 per switch', async ({ page }) => {
  await instrument(page);
  await page.goto('/?lang=ar');
  await page.waitForSelector('.para .ptext');
  await page.waitForTimeout(300);

  const steps: { action: () => Promise<void>; lang: string; viewCheck?: boolean; label: string }[] = [
    { action: () => page.getByTestId('lang-he').click(), lang: 'he', label: 'switch ar -> he' },
    { action: () => page.getByTestId('view-continuous').click(), lang: 'he', label: 'switch to continuous view' },
    { action: () => page.getByTestId('view-paragraphs').click(), lang: 'he', label: 'switch back to paragraph view' },
    { action: () => page.getByTestId('lang-ar').click(), lang: 'ar', label: 'switch he -> ar' }
  ];

  for (const step of steps) {
    const before = await clsScore(page);
    await step.action();
    await page.waitForSelector('[data-n] .ptext');
    await page.waitForTimeout(600);
    await expectContentMatchesResource(page, step.lang, 'p1');
    const delta = (await clsScore(page)) - before;
    console.log(`${step.label}: cls delta=${delta.toFixed(4)}`);
    expect(delta, `CLS during "${step.label}"`).toBeLessThanOrEqual(CLS_LIMIT);
  }
});
