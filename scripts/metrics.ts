import type { Page, ViewportSize } from 'playwright';
import {
  CLEAR_METRICS,
  INIT_INSTRUMENTATION,
  READ_METRICS,
  READ_RESOURCES,
} from './browser-scripts';

export interface ResourceRecord {
  url: string;
  status: number;
  resourceType: string;
  encoded: number;
  fromCache: boolean;
}

export interface WindowMetrics {
  longTasks: number;
  maxLongTask: number;
  cls: number;
}

export interface ScenarioResult {
  name: string;
  viewport: ViewportSize;
  mismatches: number;
  transferRatio: number;
  transferredBytes: number;
  referencedBytes: number;
  recoverMsP95: number;
  maxLongTask: number;
  cls: number;
  ttiMs: number;
  initialJsCssKiB: number;
  deletedImageFetched: boolean;
  checks: Array<{ name: string; ok: boolean; detail: string }>;
}

interface CollectedResource {
  encoded: number;
  fromCache: boolean;
  status: number;
  type: string;
}

export function attachInstrumentation(page: Page): void {
  void page.addInitScript(INIT_INSTRUMENTATION);

  page.on('response', async (response) => {
    if (response.request().resourceType() !== 'image') return;
    const metrics = (await page.evaluate('window.__bench')) as {
      resources: Record<string, CollectedResource>;
    };
    const url = response.url();
    const previous =
      metrics.resources[url] ?? {
        encoded: 0,
        fromCache: false,
        status: response.status(),
        type: 'image',
      };
    const header = response.headers()['content-length'];
    previous.encoded += header ? Number(header) : 0;
    previous.fromCache = previous.fromCache || response.status() === 304;
    metrics.resources[url] = previous;
  });
}

export async function readMetrics(page: Page): Promise<WindowMetrics> {
  return page.evaluate(READ_METRICS) as Promise<WindowMetrics>;
}

export async function readResources(page: Page): Promise<ResourceRecord[]> {
  return page.evaluate(READ_RESOURCES) as Promise<ResourceRecord[]>;
}

export async function clearMetrics(page: Page): Promise<void> {
  await page.evaluate(CLEAR_METRICS);
}
