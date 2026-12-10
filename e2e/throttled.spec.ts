import { expect, test } from '@playwright/test';
import {
  CLS_LIMIT,
  TTI_LIMIT_MS,
  collectMetrics,
  expectContentMatchesResource,
  instrument
} from './helpers';

const CONSTRAINED = {
  latency: 40,
  downloadThroughput: (1.5 * 1024 * 1024) / 8,
  uploadThroughput: (750 * 1024) / 8,
  connectionType: 'cellular3g' as const
};

for (const lang of ['ar', 'he']) {
  test(`constrained bandwidth (${lang}): CLS <= 0.05, TTI <= 2s, content intact`, async ({ page, context }) => {
    const cdp = await context.newCDPSession(page);
    await cdp.send('Network.enable');
    await cdp.send('Network.emulateNetworkConditions', { offline: false, ...CONSTRAINED });

    await instrument(page);
    await page.goto(`/?lang=${lang}`);
    await page.waitForSelector('.para .ptext');
    await page.waitForTimeout(400);

    await expectContentMatchesResource(page, lang, 'p1');

    const metrics = await collectMetrics(page);
    console.log(`[${lang} throttled] cls=${metrics.cls.toFixed(4)} tti=${metrics.tti.toFixed(0)}ms`);

    expect(metrics.cls, `CLS for ${lang} under constrained bandwidth`).toBeLessThanOrEqual(CLS_LIMIT);
    expect(metrics.tti, `TTI for ${lang} under constrained bandwidth`).toBeLessThanOrEqual(TTI_LIMIT_MS);
  });
}
