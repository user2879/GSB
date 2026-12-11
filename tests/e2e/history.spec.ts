import { expect, test } from '@playwright/test';
import { historyRows, loadFinal, replayEdits, waitEditable } from './helpers';

test.describe('需求8：编辑记录与实际改动一一对应', () => {
  test('可编辑前的并入改动按实际次数出现在记录中', async ({ page }) => {
    const finalDoc = loadFinal('standard');
    const early = finalDoc.edits.slice(0, 25);
    await page.addInitScript((batch) => {
      window.__preboot = batch as typeof batch;
    }, JSON.parse(JSON.stringify(early)));
    await page.goto('/');
    await waitEditable(page);
    const rows = await historyRows(page);
    expect(rows.sort()).toEqual(early.map((edit) => edit.gestureId).sort());
    const countText = await page.textContent('[data-testid="history-count"]');
    expect(Number(countText)).toBe(early.length);
  });

  test('记录持续增长后切换时延仍受控且记录与画布一一对应', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    await replayEdits(page, finalDoc.edits);
    const rows = await historyRows(page);
    expect(rows).toHaveLength(finalDoc.edits.length);
    expect(new Set(rows).size).toBe(finalDoc.edits.length);
    await page.evaluate(() => {
      (window as unknown as { __switchDurations: number[] }).__switchDurations = [];
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (entry.name.startsWith('switch-')) {
            (window as unknown as { __switchDurations: number[] }).__switchDurations.push(entry.duration);
          }
        }
      }).observe({ entryTypes: ['measure'] });
    });
    for (const layerId of ['L3', 'L6', 'L2', 'L5', 'L1']) {
      await page.click(`[data-testid="layer-tab-${layerId}"]`);
      await page.waitForFunction(
        (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
        layerId,
      );
    }
    const durations = await page.evaluate(
      () => (window as unknown as { __switchDurations: number[] }).__switchDurations,
    );
    const p95 = [...durations].sort((a, b) => a - b)[Math.ceil(durations.length * 0.95) - 1];
    expect(p95).toBeLessThan(400);
    const rowsAfter = await historyRows(page);
    expect(rowsAfter).toHaveLength(finalDoc.edits.length);
  });

  test('记录内容可读且与条目坐标变化对应', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    const drag = finalDoc.edits.find((edit) => edit.type === 'drag')!;
    await replayEdits(page, [drag]);
    const row = page.locator(`[data-testid="history-row-${drag.gestureId}"]`);
    await expect(row).toBeVisible();
    const text = (await row.textContent()) ?? '';
    expect(text).toContain(drag.placementId);
    expect(text).toContain(String(drag.x));
    expect(text).toContain(String(drag.y));
  });
});
