import { check, newPage, closePage, waitReady } from './lib.mjs';

const VIEWPORTS = [
  { width: 1280, height: 800 },
  { width: 480, height: 900 },
];
const SCALE = { positions: 240, cues: 60, fixtures: 80 };

export async function runCorrectness() {
  for (const viewport of VIEWPORTS) {
    const tag = `${viewport.width}x${viewport.height}`;
    const handle = await newPage(viewport, SCALE);
    const { page, url } = handle;
    await page.goto(url);
    await waitReady(page);

    const mismatch = await page.evaluate(() => {
      const { store } = window.__lightingTest;
      let bad = 0;
      const isEmpty = (id) => id % 8 === 7;
      for (const position of store.scene.positions) {
        const node = document.querySelector(`.position-node[data-position-id="${position.id}"]`);
        if (!node) { bad += 1; continue; }
        const state = node.getAttribute('data-state');
        const entry = store.getEntry(store.currentCueId, position.id);
        if (isEmpty(position.id)) {
          if (state !== 'empty' || node.hasAttribute('data-fixture-id')) bad += 1;
          continue;
        }
        if (!entry) {
          if (state === 'active') bad += 1;
          continue;
        }
        if (state !== 'active') { bad += 1; continue; }
        if (node.getAttribute('data-fixture-id') !== entry.fixtureId) bad += 1;
        if (Number(node.getAttribute('data-color-temp')) !== entry.colorTemp) bad += 1;
        if (Number(node.getAttribute('data-beam-angle')) !== entry.beamAngle) bad += 1;
      }
      return bad;
    });
    check(`[${tag}] 全灯位与 cue 表逐条对应（含空灯位）`, mismatch === 0, `不符条目=${mismatch}`);

    const singleCue = await page.evaluate(() => {
      const { store } = window.__lightingTest;
      const cue = store.scene.cues.find((item) => item.entries.length === 1);
      if (!cue) return { found: false };
      store.setCue(cue.id);
      const entry = cue.entries[0];
      const node = document.querySelector(`.position-node[data-position-id="${entry.positionId}"]`);
      return {
        found: true,
        cueId: cue.id,
        state: node?.getAttribute('data-state'),
        fixtureId: node?.getAttribute('data-fixture-id'),
        expect: entry.fixtureId,
      };
    });
    check(
      `[${tag}] 单灯 cue 正常呈现该灯`,
      singleCue.found && singleCue.state === 'active' && singleCue.fixtureId === singleCue.expect,
      JSON.stringify(singleCue),
    );

    const crossCue = await page.evaluate(() => {
      const { store } = window.__lightingTest;
      const positionId = 0;
      const cueIds = store.scene.cues
        .filter((cue) => store.getEntry(cue.id, positionId))
        .slice(0, 6)
        .map((cue) => cue.id);
      const trace = [];
      for (const cueId of cueIds) {
        store.setCue(cueId);
        const entry = store.getEntry(cueId, positionId);
        const node = document.querySelector(`.position-node[data-position-id="${positionId}"]`);
        trace.push({
          cueId,
          nodeFixture: node.getAttribute('data-fixture-id'),
          nodeTemp: Number(node.getAttribute('data-color-temp')),
          entryFixture: entry.fixtureId,
          entryTemp: entry.colorTemp,
        });
      }
      return trace;
    });
    const crossOk = crossCue.every((item) => item.nodeFixture === item.entryFixture && item.nodeTemp === item.entryTemp);
    const distinct = new Set(crossCue.map((item) => `${item.entryFixture}@${item.entryTemp}`)).size > 1;
    check(`[${tag}] 同灯位跨 cue 不串用`, crossOk && distinct, `样本=${crossCue.length}`);

    const emptyProtected = await page.evaluate(() => {
      const { store } = window.__lightingTest;
      const emptyId = store.scene.positions.find((position) => store.isEmpty(position.id)).id;
      const before = document.querySelector(`.position-node[data-position-id="${emptyId}"]`).getAttribute('data-state');
      const allowed = store.canDrop(emptyId);
      const dropped = store.dropFixture(emptyId, store.scene.fixtures[0].id);
      const after = document.querySelector(`.position-node[data-position-id="${emptyId}"]`).getAttribute('data-state');
      return { before, after, allowed, dropped };
    });
    check(
      `[${tag}] 空灯位拒绝拖放且保持空位形态`,
      emptyProtected.before === 'empty' && emptyProtected.after === 'empty' && !emptyProtected.allowed && !emptyProtected.dropped,
      JSON.stringify(emptyProtected),
    );

    await closePage(handle);
  }
}
