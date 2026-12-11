import { chromium } from 'playwright';
import { mkdirSync, writeFileSync } from 'node:fs';

const base = 'http://localhost:4173';
const browser = await chromium.launch();
const results = {};

for (const [name, width, height, switchBudget, longTaskBudget] of [
  ['desktop-1280x800', 1280, 800, 400, 220],
  ['mobile-480x900', 480, 900, 520, 286],
]) {
  const page = await browser.newPage({ viewport: { width, height } });
  await page.addInitScript(() => {
    window.__longTasks = [];
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) window.__longTasks.push({ duration: entry.duration, startTime: entry.startTime });
    }).observe({ entryTypes: ['longtask'] });
  });
  const navigationStart = Date.now();
  await page.goto(`${base}/`);
  await page.waitForFunction(() => window.__tactileMap?.editable === true);
  const navToEditable = await page.evaluate(() =>
    performance.getEntriesByName('nav-to-editable').map((m) => m.duration)[0],
  );
  const cls = await page.evaluate(async () => {
    let value = 0;
    await new Promise((resolve) => {
      const observer = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) if (!entry.hadRecentInput) value += entry.value;
      });
      observer.observe({ entryTypes: ['layout-shift'] });
      setTimeout(resolve, 400);
    });
    return value;
  });

  await page.evaluate(() => {
    window.__switchDurations = [];
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) if (entry.name.startsWith('switch-')) window.__switchDurations.push(entry.duration);
    }).observe({ entryTypes: ['measure'] });
  });
  const switchWindowStart = await page.evaluate(() => performance.now());
  const sequence = ['L2', 'L3', 'L4', 'L5', 'L6', 'L1', 'L3', 'L6', 'L2', 'L5', 'L1', 'L4'];
  for (const layerId of sequence) {
    await page.click(`[data-testid="layer-tab-${layerId}"]`);
    await page.waitForFunction(
      (id) => getComputedStyle(document.querySelector(`[data-testid="layer-group-${id}"]`)).visibility === 'visible',
      layerId,
    );
  }
  const durations = await page.evaluate(() => window.__switchDurations);
  const sorted = [...durations].sort((a, b) => a - b);
  const p95 = sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * 0.95) - 1)];
  const maxLongTaskDuringSwitch = await page.evaluate(
    (start) => Math.max(0, ...window.__longTasks.filter((t) => t.startTime >= start).map((t) => t.duration)),
    switchWindowStart,
  );
  results[name] = {
    navToEditableMs: +navToEditable.toFixed(1),
    wallTimeToEditableMs: Date.now() - navigationStart,
    cumulativeLayoutShift: +cls.toFixed(4),
    switchP95Ms: +p95.toFixed(2),
    switchSamples: durations.length,
    maxLongTaskDuringSwitchMs: +maxLongTaskDuringSwitch.toFixed(2),
    switchBudgetMs: switchBudget,
    longTaskBudgetMs: longTaskBudget,
    pass: p95 <= switchBudget && maxLongTaskDuringSwitch <= longTaskBudget,
  };
  await page.close();
}

const desktop = results['desktop-1280x800'];
const mobile = results['mobile-480x900'];
results.mobileVsDesktopGrowth = {
  p95: +(((mobile.switchP95Ms - desktop.switchP95Ms) / desktop.switchP95Ms) * 100).toFixed(1) + '%',
  longTask: +(((mobile.maxLongTaskDuringSwitchMs - desktop.maxLongTaskDuringSwitchMs) / Math.max(1, desktop.maxLongTaskDuringSwitchMs)) * 100).toFixed(1) + '%',
};
mkdirSync('artifacts', { recursive: true });
writeFileSync('artifacts/runtime-metrics.json', `${JSON.stringify(results, null, 2)}\n`);
console.log(JSON.stringify(results, null, 2));
await browser.close();
