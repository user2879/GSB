import { expect, test } from '@playwright/test';
import {
  CLS_LIMIT,
  TTI_LIMIT_MS,
  byteLimitFor,
  collectMetrics,
  expectContentMatchesResource,
  instrument
} from './helpers';

for (const lang of ['ar', 'he']) {
  test(`first screen (${lang}): CLS <= 0.05, TTI <= 2s, tiered byte budget, ordered content`, async ({ page }) => {
    await instrument(page);
    await page.goto(`/?lang=${lang}`);
    await page.waitForSelector('.para .ptext');
    await page.waitForTimeout(400);

    await expectContentMatchesResource(page, lang, 'p1');

    const metrics = await collectMetrics(page);
    console.log(`[${lang}] cls=${metrics.cls.toFixed(4)} tti=${metrics.tti.toFixed(0)}ms critical=${(metrics.criticalBytes / 1024).toFixed(1)}KiB`);
    for (const r of metrics.criticalResources) {
      console.log(`    ${(r.bytes / 1024).toFixed(1)} KiB  ${r.name.split('/').pop()}`);
    }

    expect(metrics.cls, `CLS for ${lang}`).toBeLessThanOrEqual(CLS_LIMIT);
    expect(metrics.tti, `TTI for ${lang}`).toBeLessThanOrEqual(TTI_LIMIT_MS);

    const limit = byteLimitFor(metrics.cls, metrics.tti);
    expect(
      metrics.criticalBytes,
      `critical bytes for ${lang} (limit ${limit / 1024} KiB)`
    ).toBeLessThanOrEqual(limit);
  });
}
