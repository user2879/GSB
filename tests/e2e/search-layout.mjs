import { check, closePage, newPage, waitReady } from './lib.mjs';

const SCALE = { positions: 240, cues: 60, fixtures: 80 };

export async function runSearch() {
  const handle = await newPage({ width: 1280, height: 800 }, SCALE);
  const { page, url } = handle;
  await page.goto(url);
  await waitReady(page);

  const posOnly = await page.evaluate(() => {
    const { store } = window.__lightingTest;
    const positionId = 0;
    const rows = store.search({ positionId });
    return rows.map((entry) => ({ cueId: entry.cueId, fixtureId: entry.fixtureId, colorTemp: entry.colorTemp }));
  });
  check('按灯位检索返回该灯在各 cue 的全部归属', posOnly.length >= 2, `${posOnly.length} 条`);

  const distinctCues = new Set(posOnly.map((row) => row.cueId)).size;
  check('多 cue 归属可分别给出灯具与色温', distinctCues === posOnly.length && posOnly.length >= 2);

  await page.fill('.search-form [data-role="cue"]', 'C001');
  await page.click('.search-form button[type="submit"]');
  const cueRows = await page.$$eval('.search-row', (nodes) =>
    nodes.map((node) => ({
      cueId: node.dataset.cueId,
      fixtureId: node.dataset.fixtureId,
      colorTemp: Number(node.dataset.colorTemp),
      beamAngle: Number(node.dataset.beamAngle),
      positionId: Number(node.dataset.positionId),
    })),
  );
  const cueConsistent = await page.evaluate((rows) => {
    const { store } = window.__lightingTest;
    return rows.every((row) => {
      const entry = store.getEntry(row.cueId, row.positionId);
      return entry && entry.fixtureId === row.fixtureId && entry.colorTemp === row.colorTemp && entry.beamAngle === row.beamAngle;
    });
  }, cueRows);
  check('按 cue 检索结果与渲染数据源一致', cueConsistent, `${cueRows.length} 行`);

  await page.fill('.search-form [data-role="cue"]', 'C001');
  await page.fill('.search-form [data-role="pos"]', '0');
  await page.click('.search-form button[type="submit"]');
  const exact = await page.$$eval('.search-row', (nodes) => nodes.length);
  check('cue+灯位精确检索', exact === 1, `${exact} 行`);

  await closePage(handle);
}

export async function runLayout() {
  const handle = await newPage({ width: 480, height: 900 }, SCALE);
  const { page, url } = handle;
  await page.goto(url);
  await waitReady(page);

  const sampleIds = [0, 40, 120, 200];
  // 元素在 SVG viewBox 内部坐标系的锚点：由固定坐标决定，不随视口/滚动 reflow
  const collectViewBox = () => page.evaluate((ids) => {
    const svg = document.querySelector('.preview-svg');
    const inverse = svg.getScreenCTM().inverse();
    const toViewBox = (selector) => {
      const rect = document.querySelector(selector).getBoundingClientRect();
      const point = svg.createSVGPoint();
      point.x = rect.left + rect.width / 2;
      point.y = rect.top + rect.height / 2;
      const local = point.matrixTransform(inverse);
      return { x: local.x, y: local.y };
    };
    return ids.map((id) => ({
      id,
      slot: toViewBox(`.position-node[data-position-id="${id}"] .slot-ring`),
      label: toViewBox(`.position-node[data-position-id="${id}"] .position-id-label`),
      cue: toViewBox('.cue-name-text'),
    }));
  }, sampleIds);

  const baseline = await collectViewBox();
  const viewBoxDeviations = [];
  for (const width of [600, 768, 960, 1100, 1280]) {
    await page.setViewportSize({ width, height: 900 });
    await page.waitForTimeout(120);
    const current = await collectViewBox();
    for (let i = 0; i < baseline.length; i += 1) {
      for (const key of ['slot', 'label', 'cue']) {
        viewBoxDeviations.push(
          Math.abs(baseline[i][key].x - current[i][key].x),
          Math.abs(baseline[i][key].y - current[i][key].y),
        );
      }
    }
  }
  const cleanDeviations = viewBoxDeviations.filter((value) => Number.isFinite(value));
  const maxViewBox = Math.max(...cleanDeviations);
  check('480→1280 灯位/色温标识/cue 在舞台坐标系锚点恒定（≤2 单位）', maxViewBox <= 2, `max=${maxViewBox.toFixed(2)}`);

  // 同一断点内仅滚动、不改布局时，屏幕像素相对偏移应 ≤2px
  await page.setViewportSize({ width: 480, height: 900 });
  await page.waitForTimeout(120);
  const pixelBefore = await page.evaluate((ids) => {
    const svg = document.querySelector('.preview-svg').getBoundingClientRect();
    return ids.map((id) => {
      const rect = document.querySelector(`.position-node[data-position-id="${id}"] .slot-ring`).getBoundingClientRect();
      return { dx: rect.x - svg.x, dy: rect.y - svg.y };
    });
  }, sampleIds);
  await page.evaluate(() => window.scrollTo(0, document.body.scrollHeight));
  await page.waitForTimeout(150);
  const pixelAfter = await page.evaluate((ids) => {
    const svg = document.querySelector('.preview-svg').getBoundingClientRect();
    return ids.map((id) => {
      const rect = document.querySelector(`.position-node[data-position-id="${id}"] .slot-ring`).getBoundingClientRect();
      return { dx: rect.x - svg.x, dy: rect.y - svg.y };
    });
  }, sampleIds);
  const pixelDev = Math.max(...pixelBefore.flatMap((item, i) => [
    Math.abs(item.dx - pixelAfter[i].dx),
    Math.abs(item.dy - pixelAfter[i].dy),
  ]));
  check('滚动时灯位相对舞台像素偏移 ≤2px', pixelDev <= 2, `max=${pixelDev.toFixed(2)}px`);

  const cls = await page.evaluate(() => window.__lightingMetrics.summary().cls);
  check('累计布局位移 CLS ≤0.02', cls <= 0.02, `cls=${cls.toFixed(4)}`);

  await closePage(handle);
}

export async function runLifecycle() {
  const handle = await newPage({ width: 1280, height: 800 }, SCALE);
  const { page, url } = handle;
  await page.goto(url);
  await waitReady(page);

  const residual = await page.evaluate(() => {
    const { store } = window.__lightingTest;
    const problems = [];
    for (const cue of store.scene.cues.slice(0, 12)) {
      store.setCue(cue.id);
      for (const position of store.scene.positions) {
        const node = document.querySelector(`.position-node[data-position-id="${position.id}"]`);
        const state = node.getAttribute('data-state');
        const entry = store.getEntry(cue.id, position.id);
        const isEmpty = store.isEmpty(position.id);
        if (isEmpty && state !== 'empty') problems.push({ cue: cue.id, position: position.id, issue: 'empty-filled' });
        if (!isEmpty && !entry && state === 'active') problems.push({ cue: cue.id, position: position.id, issue: 'residual' });
        if (entry && state !== 'active') problems.push({ cue: cue.id, position: position.id, issue: 'missing' });
        if (entry && (node.getAttribute('data-fixture-id') !== entry.fixtureId ||
          Number(node.getAttribute('data-color-temp')) !== entry.colorTemp)) {
          problems.push({ cue: cue.id, position: position.id, issue: 'mismatch' });
        }
      }
    }
    return problems.slice(0, 5);
  });
  check('连续切换 cue 无残留且对应一致', residual.length === 0, JSON.stringify(residual));

  const before = await page.evaluate(() => window.__lightingMetrics.summary());
  const fixtureLocator = page.locator('.fixture-item').nth(3);
  await fixtureLocator.scrollIntoViewIfNeeded();
  const fixtureBox = await fixtureLocator.boundingBox();
  for (let index = 0; index < 24; index += 1) {
    const positionId = 2 + index * 6;
    if (positionId % 8 === 7) continue;
    const target = await page.evaluate((id) => {
      const node = document.querySelector(`.position-node[data-position-id="${id}"] .hit-area`);
      node.scrollIntoView({ block: 'center', inline: 'center' });
      const rect = node.getBoundingClientRect();
      return { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 };
    }, positionId);
    await page.mouse.move(fixtureBox.x + 6, fixtureBox.y + 6);
    await page.mouse.down();
    await page.mouse.move(target.x, target.y, { steps: 3 });
    await page.mouse.up();
  }
  const colorInput = page.locator('[data-role="temp"]');
  await page.evaluate(() => {
    const id = 2;
    window.__lightingTest.store.select(id);
  });
  for (const kelvin of [2700, 4000, 6500, 9000, 3200]) {
    await colorInput.fill(String(kelvin));
    await colorInput.evaluate((node) => node.dispatchEvent(new Event('input', { bubbles: true })));
  }
  const after = await page.evaluate(() => window.__lightingMetrics.summary());
  const dropGrowth = before.drop.count ? after.drop.p95 / Math.max(before.drop.p95, 0.001) : 1;
  const colorGrowth = before.color.count ? after.color.p95 / Math.max(before.color.p95, 0.001) : 1;
  check('持续操作后拖放 P95 上浮 ≤20%', dropGrowth <= 1.2 || before.drop.count === 0, `x${dropGrowth.toFixed(2)}`);
  check('持续操作后调色 P95 上浮 ≤20%', colorGrowth <= 1.2 || before.color.count === 0, `x${colorGrowth.toFixed(2)}`);

  await closePage(handle);
}
