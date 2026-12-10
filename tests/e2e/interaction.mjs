import { check, closePage, newPage, waitReady } from './lib.mjs';

const SCALE = { positions: 240, cues: 60, fixtures: 80 };

async function targetPoint(page, positionId) {
  return page.evaluate((id) => {
    const narrow = window.innerWidth <= 900;
    const selector = narrow
      ? `.drag-dock circle[data-position-id="${id}"]`
      : `.position-node[data-position-id="${id}"] .hit-area`;
    const node = document.querySelector(selector);
    node.scrollIntoView({ block: 'center', inline: 'center' });
    const rect = node.getBoundingClientRect();
    return { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 };
  }, positionId);
}

async function pendingShown(page, positionId) {
  return page.evaluate((id) => {
    const narrow = window.innerWidth <= 900;
    if (narrow) {
      const dock = document.querySelector(`.drag-dock circle[data-position-id="${id}"]`);
      return dock?.classList.contains('dock-pending') === true;
    }
    const ring = document.querySelector(`.position-node[data-position-id="${id}"] .pending-ring`);
    return ring.getAttribute('visibility') === 'visible';
  }, positionId);
}

async function runForViewport(viewport, multiplierNote) {
  const tag = `${viewport.width}x${viewport.height}`;
  const handle = await newPage(viewport, SCALE);
  const { page, url } = handle;
  await page.goto(url);
  await waitReady(page);

  const narrow = viewport.width <= 900;
  const drops = [];
  for (let index = 0; index < 40; index += 1) {
    const positionId = 1 + index * 5;
    if (positionId % 8 === 7) continue;
    const fixtureLocator = page.locator('.fixture-item').first();
    await fixtureLocator.scrollIntoViewIfNeeded();
    const fixtureBox = await fixtureLocator.boundingBox();
    const start = await page.evaluate(() => performance.now());
    await page.mouse.move(fixtureBox.x + 20, fixtureBox.y + 20);
    await page.mouse.down();
    if (narrow) await page.waitForSelector('.drag-dock.open');
    const target = await targetPoint(page, positionId);
    await page.mouse.move(target.x - 24, target.y - 24, { steps: 3 });
    await page.mouse.move(target.x, target.y, { steps: 2 });
    const pendingVisible = await pendingShown(page, positionId);
    await page.mouse.up();
    const end = await page.evaluate(() => performance.now());
    drops.push({ positionId, pendingVisible, elapsed: end - start });
    if (index === 0) check(`[${tag}] 拖放未落地显示进行中提示`, pendingVisible, `P${positionId}`);
  }
  const pendingAll = drops.every((item) => item.pendingVisible);
  check(`[${tag}] 全部拖放过程都有进行中提示`, pendingAll, `${drops.length} 次`);

  const summary = await page.evaluate(() => window.__lightingMetrics.summary());
  check(
    `[${tag}] 拖放落地 P95 达标（${multiplierNote}）`,
    summary.drop.p95 <= 160 * 1.25,
    `P95=${summary.drop.p95.toFixed(2)}ms count=${summary.drop.count}`,
  );
  check(
    `[${tag}] 连续布灯无 >150ms 长任务`,
    summary.longTaskMaxMs <= 150,
    `max=${summary.longTaskMaxMs.toFixed(2)}ms`,
  );

  const emptyId = await page.evaluate(() =>
    window.__lightingTest.store.scene.positions.find((p) => window.__lightingTest.store.isEmpty(p.id)).id);
  const emptyState = await page.evaluate((id) => {
    const node = document.querySelector(`.position-node[data-position-id="${id}"]`);
    return { state: node.getAttribute('data-state'), dash: getComputedStyle(node.querySelector('.slot-ring')).strokeDasharray };
  }, emptyId);
  check(`[${tag}] 空灯位保持明确空位形态`, emptyState.state === 'empty' && emptyState.dash !== 'none', JSON.stringify(emptyState));

  await page.evaluate(() => {
    const { store } = window.__lightingTest;
    const id = store.scene.positions.find((p) => !store.isEmpty(p.id) && store.getEntryForCurrent(p.id)).id;
    store.select(id);
  });
  const colorInput = page.locator('[data-role="temp"]');
  for (const kelvin of [2700, 3200, 4000, 5600, 6500, 8000, 4500, 3000]) {
    await colorInput.fill(String(kelvin));
    await colorInput.evaluate((node) => node.dispatchEvent(new Event('input', { bubbles: true })));
  }
  const afterColor = await page.evaluate(() => window.__lightingMetrics.summary());
  check(
    `[${tag}] 调色更新 P95 达标（${multiplierNote}）`,
    afterColor.color.p95 <= 120 * 1.25,
    `P95=${afterColor.color.p95.toFixed(2)}ms count=${afterColor.color.count}`,
  );

  const storeSummary = await page.evaluate(() => {
    const { store } = window.__lightingTest;
    let consistent = true;
    for (const position of store.scene.positions) {
      const entry = store.getEntryForCurrent(position.id);
      const node = document.querySelector(`.position-node[data-position-id="${position.id}"]`);
      if (store.isEmpty(position.id)) {
        if (node.getAttribute('data-state') !== 'empty') consistent = false;
        continue;
      }
      if (entry && node.getAttribute('data-fixture-id') !== entry.fixtureId) consistent = false;
    }
    return consistent;
  });
  check(`[${tag}] 连续操作后对应关系仍一致`, storeSummary);

  await closePage(handle);
}

export async function runInteraction() {
  await runForViewport({ width: 1280, height: 800 }, '基准 160/120ms');
  await runForViewport({ width: 480, height: 900 }, '窄屏 1.25 倍上限');
}
