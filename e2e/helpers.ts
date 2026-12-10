import { expect, type Page } from '@playwright/test';
import fs from 'node:fs';
import path from 'node:path';

export interface ShiftEntry {
  t: number;
  v: number;
}

export interface PageMetrics {
  cls: number;
  tti: number;
  criticalBytes: number;
  criticalResources: { name: string; bytes: number }[];
  shifts: ShiftEntry[];
}

const CLS_OBSERVER = `(() => {
  const log = { entries: [], score: 0 };
  let sessionValue = 0;
  let sessionEntries = [];
  let lastEntry = null;
  try {
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        if (entry.hadRecentInput) continue;
        const first = sessionEntries[0];
        if (lastEntry && (entry.startTime - lastEntry.startTime > 1000 || entry.startTime - first.startTime > 5000)) {
          log.score = Math.max(log.score, sessionValue);
          sessionValue = 0;
          sessionEntries = [];
        }
        sessionValue += entry.value;
        sessionEntries.push(entry);
        lastEntry = entry;
        log.entries.push({ t: entry.startTime, v: entry.value });
        log.score = Math.max(log.score, sessionValue);
      }
    }).observe({ type: 'layout-shift', buffered: true });
  } catch (err) { /* layout-shift unsupported */ }
  window.__clsLog = log;
})();`;

export async function instrument(page: Page): Promise<void> {
  await page.addInitScript(CLS_OBSERVER);
}

export async function collectMetrics(page: Page): Promise<PageMetrics> {
  return page.evaluate(async () => {
    await (document as any).fonts.ready;
    const nav = performance.getEntriesByType('navigation')[0] as PerformanceNavigationTiming;
    const resources = performance.getEntriesByType('resource') as PerformanceResourceTiming[];
    const isCritical = (name: string) => /\.(js|css|woff2?|ttf|otf)(\?|$)/.test(name);
    const critical = resources.filter((r) => isCritical(r.name));
    const lastCriticalEnd = critical.reduce((m, r) => Math.max(m, r.responseEnd), 0);
    const tti = Math.max(nav.domInteractive, lastCriticalEnd, performance.now());
    const criticalResources = critical.map((r) => ({
      name: r.name,
      bytes: r.transferSize || r.encodedBodySize || 0
    }));
    const criticalBytes = criticalResources.reduce((s, r) => s + r.bytes, 0);
    const log = (window as any).__clsLog;
    return { cls: log.score, tti, criticalBytes, criticalResources, shifts: log.entries };
  });
}

export function expectedParagraphs(lang: string, pageId: string): { n: string; text: string }[] {
  const file = path.join(process.cwd(), 'src', 'data', 'transcriptions', lang, `${pageId}.json`);
  const data = JSON.parse(fs.readFileSync(file, 'utf-8'));
  return data.paragraphs;
}

export async function renderedParagraphs(page: Page): Promise<{ n: string; text: string }[]> {
  return page.$$eval('[data-n]', (nodes) =>
    nodes.map((node) => ({
      n: node.getAttribute('data-n') || '',
      text: (node.querySelector('.ptext') as HTMLElement).textContent || ''
    }))
  );
}

export async function expectContentMatchesResource(page: Page, lang: string, pageId: string): Promise<void> {
  const expected = expectedParagraphs(lang, pageId);
  const rendered = await renderedParagraphs(page);
  expect(rendered.length, `paragraph count for ${lang}/${pageId}`).toBe(expected.length);
  expect(rendered.map((p) => p.n)).toEqual(expected.map((p) => p.n));
  expect(rendered.map((p) => p.text)).toEqual(expected.map((p) => p.text));
}

export const CLS_LIMIT = 0.05;
export const CLS_RELAXED_LIMIT = 0.03;
export const TTI_LIMIT_MS = 2000;
export const TTI_RELAXED_LIMIT_MS = 1600;
export const BYTES_LIMIT_STRICT = 320 * 1024;
export const BYTES_LIMIT_RELAXED = 420 * 1024;

export function byteLimitFor(cls: number, tti: number): number {
  return cls <= CLS_RELAXED_LIMIT && tti <= TTI_RELAXED_LIMIT_MS
    ? BYTES_LIMIT_RELAXED
    : BYTES_LIMIT_STRICT;
}
