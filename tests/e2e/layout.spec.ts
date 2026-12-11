import { expect, test } from '@playwright/test';
import { waitEditable } from './helpers';

async function layoutSnapshot(page: import('@playwright/test').Page) {
  return page.evaluate(() => {
    const pick = (selector: string) => {
      const element = document.querySelector(selector);
      if (!element) return null;
      const rect = element.getBoundingClientRect();
      return { x: rect.x, y: rect.y, width: rect.width, height: rect.height };
    };
    return {
      canvas: pick('[data-testid="canvas-wrap"]'),
      panel: pick('[data-testid="symbol-panel"]'),
      controls: pick('[data-testid="layer-controls"]'),
      header: pick('[data-testid="header"]'),
      panelItems: document.querySelectorAll('[data-testid^="panel-item-"]').length,
      tabs: document.querySelectorAll('[data-testid^="layer-tab-"]').length,
    };
  });
}

test.describe('需求5：布局偏差、位移、可见性', () => {
  test('两视口下控件齐全、画布逻辑面积与面板条目不减少', async ({ page, viewport }) => {
    await page.addInitScript(() => {
      (window as unknown as { __cls: number }).__cls = 0;
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (!(entry as PerformanceEntry & { hadRecentInput: boolean }).hadRecentInput) {
            (window as unknown as { __cls: number }).__cls += entry.value;
          }
        }
      }).observe({ entryTypes: ['layout-shift'] });
    });
    await page.goto('/');
    await waitEditable(page);
    const snapshot = await layoutSnapshot(page);
    expect(snapshot.canvas).toBeTruthy();
    expect(snapshot.panel).toBeTruthy();
    expect(snapshot.controls).toBeTruthy();
    expect(snapshot.tabs).toBe(6);
    expect(snapshot.panelItems).toBe(50);
    const svgBox = await page.locator('[data-testid="canvas"]').boundingBox();
    expect(svgBox!.width).toBeGreaterThan(viewport!.width * 0.6);
    expect(svgBox!.height).toBeGreaterThan(150);
    const cls = await page.evaluate(() => (window as unknown as { __cls: number }).__cls);
    expect(cls).toBeLessThan(0.02);

    await page.click('[data-testid="layer-tab-L3"]');
    await page.waitForFunction(
      () => getComputedStyle(document.querySelector('[data-testid="layer-group-L3"]')!).visibility === 'visible',
    );
    const clsAfterSwitch = await page.evaluate(() => (window as unknown as { __cls: number }).__cls);
    expect(clsAfterSwitch).toBeLessThan(0.02);
    const after = await layoutSnapshot(page);
    const drift = (a: number, b: number) => Math.abs(a - b);
    expect(drift(snapshot.canvas!.x, after.canvas!.x)).toBeLessThanOrEqual(2);
    expect(drift(snapshot.canvas!.y, after.canvas!.y)).toBeLessThanOrEqual(2);
    expect(drift(snapshot.panel!.x, after.panel!.x)).toBeLessThanOrEqual(2);
    expect(drift(snapshot.controls!.x, after.controls!.x)).toBeLessThanOrEqual(2);
  });

  test('同视口内从加载到可编辑没有可见跳动', async ({ page }) => {
    await page.addInitScript(() => {
      (window as unknown as { __shifts: { value: number; name: string }[] }).__shifts = [];
      new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          (window as unknown as { __shifts: { value: number; name: string }[] }).__shifts.push({
            value: entry.value,
            name: entry.name,
          });
        }
      }).observe({ entryTypes: ['layout-shift'] });
    });
    await page.goto('/');
    await waitEditable(page);
    await page.waitForTimeout(300);
    const shifts = await page.evaluate(
      () => (window as unknown as { __shifts: { value: number }[] }).__shifts,
    );
    expect(shifts.reduce((sum, shift) => sum + shift.value, 0)).toBeLessThan(0.02);
  });
});
