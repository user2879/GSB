import { chromium } from 'playwright';

export const BASE = 'http://127.0.0.1:8413';
export const CDP = 'http://127.0.0.1:9222';

export async function newPage(viewport, scale) {
  const browser = await chromium.connectOverCDP(CDP);
  const context = await browser.newContext({
    viewport,
    deviceScaleFactor: 1,
    reducedMotion: 'reduce',
  });
  const page = await context.newPage();
  const query = scale ? `?scale=${scale.positions}-${scale.cues}-${scale.fixtures}` : '';
  return { browser, context, page, url: `${BASE}/${query}` };
}

export async function closePage(handle) {
  const { context, browser } = handle;
  await context.close().catch(() => undefined);
  await browser.close().catch(() => undefined);
}

export async function waitReady(page) {
  await page.waitForSelector('#app[data-ready="true"]', { timeout: 15000 });
  await page.waitForSelector('.position-node', { timeout: 15000 });
}

export function isEmptyPosition(positionId) {
  return positionId % 8 === 7;
}

export const results = [];
export function check(name, passed, detail = '') {
  results.push({ name, passed: Boolean(passed), detail });
  console.log(`${passed ? 'PASS' : 'FAIL'}  ${name}${detail ? ` — ${detail}` : ''}`);
}

export async function summary() {
  const failed = results.filter((item) => !item.passed);
  console.log(`\n==== ${results.length - failed.length}/${results.length} checks passed ====`);
  if (failed.length) {
    for (const item of failed) console.log(`FAILED: ${item.name} ${item.detail}`);
    process.exitCode = 1;
  }
}

export async function nodeAttrs(page, positionId) {
  return page.$$eval(
    `.position-node[data-position-id="${positionId}"]`,
    (nodes) => {
      const node = nodes[0];
      if (!node) return null;
      return {
        state: node.getAttribute('data-state'),
        fixtureId: node.getAttribute('data-fixture-id'),
        colorTemp: node.getAttribute('data-color-temp'),
        beamAngle: node.getAttribute('data-beam-angle'),
        cueId: node.getAttribute('data-cue-id'),
      };
    },
  );
}

export async function expectedEntry(page, cueId, positionId) {
  return page.evaluate(
    ({ cueId, positionId }) => {
      const entry = window.__lightingTest.store.getEntry(cueId, positionId);
      return entry ? { ...entry } : null;
    },
    { cueId, positionId },
  );
}
