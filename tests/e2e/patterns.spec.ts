import { expect, test } from '@playwright/test';
import { loadMap, waitEditable } from './helpers';

test.describe('需求7：图样取回中与无图样状态可区分', () => {
  test('无图样条目显示区域编号与符号编号，且不长期停留在等待态', async ({ page }) => {
    await page.goto('/?patternDelay=800');
    await waitEditable(page);
    const data = loadMap('standard');
    const missing = data.symbols.filter((symbol) => symbol.patternFile === null);
    expect(missing.length).toBeGreaterThan(0);
    const first = missing[0];
    const region = data.placements.find((placement) => placement.symbolId === first.id)!;
    await page.click(`[data-testid="layer-tab-${region.layerId}"]`);
    await page.waitForFunction(
      (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
      region.layerId,
    );
    const missingNode = page
      .locator('[data-testid="canvas"]')
      .locator(`[data-testid="glyph-missing-${first.id}"]`)
      .filter({ hasText: region.regionId })
      .first();
    await expect(missingNode).toBeVisible();
    const text = (await missingNode.textContent()) ?? '';
    expect(text).toContain(first.id);
    expect(text).toContain(region.regionId);
    await expect(
      page.locator('[data-testid="canvas"]').locator(`[data-testid="glyph-pending-${first.id}"]`),
    ).toHaveCount(0);

    const pendingSymbol = data.symbols.find((symbol) => symbol.patternFile !== null)!;
    const pendingPlacement = data.placements.find(
      (placement) => placement.symbolId === pendingSymbol.id,
    )!;
    await page.click(`[data-testid="layer-tab-${pendingPlacement.layerId}"]`);
    await page.waitForFunction(
      (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
      pendingPlacement.layerId,
    );
    const pendingOrReady = page
      .locator(`[data-testid="layer-group-${pendingPlacement.layerId}"]`)
      .locator(
        `[data-testid="glyph-pending-${pendingSymbol.id}"], [data-testid="glyph-ready-${pendingSymbol.id}"]`,
      )
      .first();
    await expect(pendingOrReady).toBeVisible();
    await expect(
      page
        .locator(`[data-testid="layer-group-${pendingPlacement.layerId}"]`)
        .locator(`[data-testid="glyph-ready-${pendingSymbol.id}"]`)
        .first(),
    ).toBeVisible({ timeout: 5000 });
  });

  test('切换到任一图层后区分关系依然成立', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const data = loadMap('standard');
    const missing = data.symbols.filter((symbol) => symbol.patternFile === null);
    for (const layer of data.layers) {
      await page.click(`[data-testid="layer-tab-${layer.id}"]`);
      await page.waitForFunction(
        (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
        layer.id,
      );
      const hasMissingInLayer = data.placements.some(
        (placement) =>
          placement.layerId === layer.id && missing.some((symbol) => symbol.id === placement.symbolId),
      );
      if (hasMissingInLayer) {
        const present = data.placements.find(
          (placement) =>
            placement.layerId === layer.id &&
            missing.some((symbol) => symbol.id === placement.symbolId),
        )!;
        const symbolId = present.symbolId;
        await expect(
          page
            .locator(`[data-testid="layer-group-${layer.id}"]`)
            .locator(`[data-testid="glyph-missing-${symbolId}"]`)
            .first(),
        ).toBeVisible();
      }
    }
  });
});

test.describe('需求7补充：图样取回错误与无图样是两种状态', () => {
  test('损坏的图样文件呈现错误态而非无图样态或长期等待态', async ({ page }) => {
    await page.goto('/?dataset=broken');
    await waitEditable(page);
    const data = loadMap('broken');
    const placement = data.placements.find((item) => item.symbolId === 'S001')!;
    await page.click(`[data-testid="layer-tab-${placement.layerId}"]`);
    await page.waitForFunction(
      (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
      placement.layerId,
    );
    await expect(
      page
        .locator(`[data-testid="layer-group-${placement.layerId}"]`)
        .locator('[data-testid="glyph-error-S001"]')
        .first(),
    ).toBeVisible({ timeout: 8000 });
    const missingSymbol = data.symbols.find((symbol) => symbol.patternFile === null)!;
    await expect(
      page.locator('[data-testid="canvas"]').locator(`[data-testid="glyph-missing-${missingSymbol.id}"]`).first(),
    ).toBeHidden();
  });
});
