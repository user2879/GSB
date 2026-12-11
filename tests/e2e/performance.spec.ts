import { expect, test } from '@playwright/test';
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';
import { waitEditable } from './helpers';

function collectAssetBytes(dir: string, acc: { raw: number; gzip: number }): void {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = join(dir, entry.name);
    if (entry.isDirectory()) {
      collectAssetBytes(full, acc);
    } else if (/\.(js|css)$/.test(entry.name)) {
      acc.raw += statSync(full).size;
      acc.gzip += gzipSync(readFileSync(full), { level: 9 }).length;
    }
  }
}

test.describe('需求3：体积与可编辑时刻', () => {
  test('首屏 JS+CSS 体积满足 180 KiB 组合', async ({ page }) => {
    const totals = { raw: 0, gzip: 0 };
    collectAssetBytes('dist/assets', totals);
    expect(totals.gzip).toBeLessThan(180 * 1024);
    expect(totals.raw).toBeLessThan(300 * 1024);
    test.info().attach('asset-bytes', {
      body: JSON.stringify({ rawBytes: totals.raw, gzipBytes: totals.gzip }),
      contentType: 'application/json',
    });

    await page.addInitScript(() => {
      (window as unknown as { __longTasks: number[] }).__longTasks = [];
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          (window as unknown as { __longTasks: number[] }).__longTasks.push(entry.duration);
        }
      }).observe({ entryTypes: ['longtask'] });
    });
    const start = Date.now();
    await page.goto('/');
    await waitEditable(page);
    const elapsedMs = Date.now() - start;
    const measure = await page.evaluate(() =>
      performance.getEntriesByName('nav-to-editable').map((entry) => entry.duration),
    );
    expect(measure[0] ?? elapsedMs).toBeLessThan(1600);
  });
});

test.describe('需求4：图层切换时延与长任务', () => {
  const cases: { name: string; threshold: number }[] = [
    { name: '1280 视口', threshold: 400 },
    { name: '480 视口', threshold: 520 },
  ];
  for (const item of cases) {
    test(`P95 切换时延与长任务（${item.name}）`, async ({ page }) => {
      await page.addInitScript(() => {
        (window as unknown as { __longTasks: { duration: number; startTime: number }[] }).__longTasks = [];
        new PerformanceObserver((list) => {
          for (const entry of list.getEntries()) {
            (window as unknown as { __longTasks: { duration: number; startTime: number }[] }).__longTasks.push({
              duration: entry.duration,
              startTime: entry.startTime,
            });
          }
        }).observe({ entryTypes: ['longtask'] });
      });
      await page.goto('/');
      await waitEditable(page);
      const switchStart = await page.evaluate(() => performance.now());
      await page.evaluate(() => {
        (window as unknown as { __switchDurations: number[] }).__switchDurations = [];
        const observer = new PerformanceObserver((list) => {
          for (const entry of list.getEntries()) {
            if (entry.name.startsWith('switch-')) {
              (window as unknown as { __switchDurations: number[] }).__switchDurations.push(
                entry.duration,
              );
            }
          }
        });
        observer.observe({ entryTypes: ['measure'] });
      });
      await page.click('[data-testid="layer-tab-L2"]');
      await page.waitForSelector('[data-testid="layer-group-L2"][style*="visible"]');
      const layerIds = ['L1', 'L3', 'L4', 'L5', 'L6', 'L2', 'L4', 'L1'];
      for (const layerId of layerIds) {
        await page.click(`[data-testid="layer-tab-${layerId}"]`);
        await page.waitForFunction(
          (id) => {
            const group = document.querySelector(`[data-testid="layer-group-${id}"]`);
            return group && getComputedStyle(group).visibility === 'visible';
          },
          layerId,
        );
      }
      const durations = await page.evaluate(
        () => (window as unknown as { __switchDurations: number[] }).__switchDurations,
      );
      expect(durations.length).toBeGreaterThan(8);
      const sorted = [...durations].sort((a, b) => a - b);
      const p95 = sorted[Math.min(sorted.length - 1, Math.ceil(sorted.length * 0.95) - 1)];
      expect(p95).toBeLessThan(item.threshold);
      const longTasks = await page.evaluate((startTs) =>
        (window as unknown as { __longTasks: { duration: number; startTime: number }[] }).__longTasks
          .filter((task) => task.startTime >= startTs && task.duration > 220)
          .map((task) => task.duration),
      switchStart);
      expect(longTasks, `长任务: ${JSON.stringify(longTasks)}`).toEqual([]);
      test.info().attach('switch-metrics', {
        body: JSON.stringify({ p95, samples: durations }),
        contentType: 'application/json',
      });
    });
  }

  test('尚未可编辑时的图层切换在可编辑后无空白期', async ({ page }) => {
    await page.addInitScript(() => {
      window.__preboot = [{ __type: 'switchLayer', layerId: 'L4' }];
    });
    await page.goto('/');
    await waitEditable(page);
    const visibility = await page.evaluate(() => {
      const group = document.querySelector('[data-testid="layer-group-L4"]');
      return group ? getComputedStyle(group).visibility : 'absent';
    });
    expect(visibility).toBe('visible');
    const indicator = await page.textContent('[data-testid="layer-indicator"]');
    expect(indicator).toContain('压纹图层 4');
  });
});
