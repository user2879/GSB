import { expect, test } from '@playwright/test';
import {
  assertMatchesFinal,
  currentPlacements,
  expectedFinal,
  historyRows,
  loadFinal,
  loadMap,
  replayEdits,
  waitEditable,
} from './helpers';

test.describe('需求1：最终稿逐条一致', () => {
  test('全部编辑回放后坐标、图层归属、序号与人工最终稿完全一致', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    await replayEdits(page, finalDoc.edits);
    await assertMatchesFinal(page);
  });

  test('单符号区域、自交/重复顶点轮廓、单区域图层中的条目同样成立', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    await replayEdits(page, finalDoc.edits);
    const placements = await currentPlacements(page);
    const data = loadMap('standard');
    const specialRegions = data.regions
      .filter((region) => region.kind !== 'normal')
      .map((region) => region.id);
    const singleRegionLayer = data.layers.find((layer) =>
      data.regions.every((region) => region.layerId !== layer.id || region.id === data.regions.at(-1)?.id),
    )?.id;
    const expected = expectedFinal('standard');
    for (const id of expected.keys()) {
      const placement = placements[id];
      expect(placement, id).toBeTruthy();
      const region = data.regions.find((item) => item.id === placement.regionId);
      expect(region, id).toBeTruthy();
      if (specialRegions.includes(region!.id) || placement.layerId === singleRegionLayer) {
        const wanted = expected.get(id)!;
        expect([placement.x, placement.y, placement.layerId, placement.seq]).toEqual([
          wanted.x,
          wanted.y,
          wanted.layerId,
          wanted.seq,
        ]);
      }
    }
    const singleSymbolRegion = data.regions.find((region) => region.kind === 'single-symbol')!;
    const count = Object.values(placements).filter((p) => p.regionId === singleSymbolRegion.id).length;
    expect(count).toBe(1);
  });

  test('最大规模资料（120 区域 / 1200 条目）仍逐条一致', async ({ page }) => {
    await page.goto('/?dataset=large');
    await waitEditable(page);
    const finalDoc = loadFinal('large');
    await replayEdits(page, finalDoc.edits);
    await assertMatchesFinal(page, 'large');
  });
});

test.describe('需求2：三个时机的拖动与记录次数', () => {
  test('可编辑之前发出的拖动被完整并入且只记录一次', async ({ page }) => {
    const finalDoc = loadFinal('standard');
    const early = finalDoc.edits.slice(0, 40);
    await page.addInitScript((batch) => {
      window.__preboot = batch as typeof batch;
    }, JSON.parse(JSON.stringify(early)));
    await page.goto('/');
    await waitEditable(page);
    expect(await page.evaluate(() => window.__tactileMap!.flushedCount() as number)).toBe(early.length);
    await replayEdits(page, finalDoc.edits.slice(40));
    await assertMatchesFinal(page);
    const rows = await historyRows(page);
    expect(rows.sort()).toEqual(finalDoc.edits.map((edit) => edit.gestureId).sort());
    expect(new Set(rows).size).toBe(rows.length);
  });

  test('跨越可编辑时刻的真实指针拖动不丢失、不重复', async ({ page }) => {
    await page.goto('/');
    const data = loadMap('standard');
    const layerId = data.placements.find((placement) => placement.id === 'P0001')!.layerId;
    await page.evaluate((id) => window.__prebootApi!.switchLayer(id), layerId);
    const target = page.locator('[data-testid="placement-P0001"]');
    const boxBefore = await target.boundingBox();
    expect(boxBefore).toBeTruthy();
    const endX = boxBefore!.x + 90;
    const endY = boxBefore!.y + 60;
    await page.mouse.move(boxBefore!.x + 5, boxBefore!.y + 5);
    await page.mouse.down();
    await page.mouse.move(boxBefore!.x + 30, boxBefore!.y + 20, { steps: 2 });
    await waitEditable(page);
    await page.mouse.move(endX, endY, { steps: 4 });
    await page.mouse.up();
    const placement = await page.evaluate(
      () => (window.__tactileMap!.getState() as { placements: Record<string, { x: number; y: number }> }).placements.P0001,
    );
    expect(placement.x).toBeGreaterThan(0);
    expect(placement.y).toBeGreaterThan(0);
    const rows = await historyRows(page);
    expect(rows.filter((id) => id.startsWith('ptr-'))).toHaveLength(1);
  });

  test('可编辑之后的真实指针拖动按网格落点且只记录一次', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const data = loadMap('standard');
    const layerId = data.placements.find((placement) => placement.id === 'P0002')!.layerId;
    await page.click(`[data-testid="layer-tab-${layerId}"]`);
    const target = page.locator('[data-testid="placement-P0002"]');
    const box = await target.boundingBox();
    expect(box).toBeTruthy();
    await page.mouse.move(box!.x + 4, box!.y + 4);
    await page.mouse.down();
    await page.mouse.move(box!.x + 120, box!.y + 70, { steps: 5 });
    await page.mouse.up();
    const placement = await page.evaluate(
      () => (window.__tactileMap!.getState() as { placements: Record<string, { x: number; y: number }> }).placements.P0002,
    );
    expect(placement.x % data.canvas.grid).toBe(0);
    expect(placement.y % data.canvas.grid).toBe(0);
    const rows = await historyRows(page);
    expect(rows).toHaveLength(1);
  });

  test('连续快速拖动批：次数精确、无重复无丢失', async ({ page }) => {
    await page.goto('/');
    await waitEditable(page);
    const finalDoc = loadFinal('standard');
    const batch = finalDoc.edits.filter((edit) => edit.type === 'drag').slice(0, 60);
    await page.evaluate((commands) => {
      for (const command of commands) window.__prebootApi!.dispatch(command);
    }, batch);
    const rows = await historyRows(page);
    expect(rows).toHaveLength(batch.length);
    expect(new Set(rows).size).toBe(batch.length);
  });

  test('三种时机混合后仍与最终稿一致且每条编辑恰好一次', async ({ page }) => {
    const finalDoc = loadFinal('standard');
    const edits = finalDoc.edits;
    await page.addInitScript((batch) => {
      window.__preboot = batch as typeof batch;
    }, JSON.parse(JSON.stringify(edits.slice(0, 30))));
    await page.goto('/');
    await waitEditable(page);
    const data = loadMap('standard');
    const layerId = data.placements.find((placement) => placement.id === 'P0003')!.layerId;
    await page.click(`[data-testid="layer-tab-${layerId}"]`);
    await replayEdits(page, edits.slice(30, 120));
    const target = page.locator('[data-testid="placement-P0003"]');
    const box = await target.boundingBox();
    expect(box).toBeTruthy();
    await page.mouse.move(box!.x + 3, box!.y + 3);
    await page.mouse.down();
    await page.mouse.move(box!.x + 50, box!.y + 40, { steps: 3 });
    await page.mouse.up();
    const rows = await historyRows(page);
    const replayedIds = edits.slice(0, 120).map((edit) => edit.gestureId);
    for (const id of replayedIds) expect(rows).toContain(id);
    expect(rows.filter((id) => id.startsWith('ptr-'))).toHaveLength(1);
    expect(new Set(rows).size).toBe(rows.length);
    expect(rows).toHaveLength(120 + 1);
  });
});

test.describe('需求1补充：图层内序号连续无空洞', () => {
  for (const dataset of ['standard', 'large'] as const) {
    test(`${dataset} 最终稿每个图层序号从 0 连续编号`, async ({ page }) => {
      await page.goto(dataset === 'large' ? '/?dataset=large' : '/');
      await waitEditable(page);
      const finalDoc = loadFinal(dataset);
      await replayEdits(page, finalDoc.edits);
      const placements = await currentPlacements(page);
      const byLayer = new Map<string, number[]>();
      for (const placement of Object.values(placements)) {
        const list = byLayer.get(placement.layerId) ?? [];
        list.push(placement.seq);
        byLayer.set(placement.layerId, list);
      }
      for (const [layerId, seqs] of byLayer) {
        const sorted = [...seqs].sort((a, b) => a - b);
        expect(sorted, layerId).toEqual(sorted.map((_, index) => index));
      }
    });
  }
});
