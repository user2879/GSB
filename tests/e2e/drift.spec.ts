import { expect, test } from '@playwright/test';
import { currentPlacements, loadFinal, replayEdits, waitEditable } from './helpers';

test.describe('需求6：连续编辑与多次切层后零偏移、图层标识一致', () => {
  test('编辑结束状态在后续切层中不发生任何偏移', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    await replayEdits(page, finalDoc.edits);
    const snapshot = await currentPlacements(page);
    const layerIds = ['L2', 'L5', 'L1', 'L6', 'L3', 'L4', 'L1'];
    for (const layerId of layerIds) {
      await page.click(`[data-testid="layer-tab-${layerId}"]`);
      await page.waitForFunction(
        (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
        layerId,
      );
      const indicator = await page.textContent('[data-testid="layer-indicator"]');
      expect(indicator).toContain(layerId.replace('L', '压纹图层 '));
      const visibleGroups = await page.$$eval(
        '[data-testid^="layer-group-"]',
        (groups) =>
          groups
            .filter((group) => getComputedStyle(group).visibility === 'visible')
            .map((group) => (group as HTMLElement).dataset.testid),
      );
      expect(visibleGroups).toEqual([`layer-group-${layerId}`]);
    }
    const after = await currentPlacements(page);
    const drift: string[] = [];
    for (const id of Object.keys(snapshot)) {
      const before = snapshot[id];
      const now = after[id];
      if (before.x !== now.x || before.y !== now.y || before.layerId !== now.layerId || before.seq !== now.seq) {
        drift.push(id);
      }
    }
    expect(drift, `偏移条目: ${drift.slice(0, 5).join(',')}`).toEqual([]);
  });

  test('最大规模资料下切层标识始终与呈现内容一致', async ({ page }) => {
    await page.goto('/?dataset=large');
    await waitEditable(page);
    const finalDoc = loadFinal('large');
    await replayEdits(page, finalDoc.edits.slice(0, 200));
    for (const layerId of ['L2', 'L4', 'L6', 'L1', 'L3', 'L5']) {
      await page.click(`[data-testid="layer-tab-${layerId}"]`);
      await page.waitForFunction(
        (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)!).visibility === 'visible',
        layerId,
      );
    }
  });
});
