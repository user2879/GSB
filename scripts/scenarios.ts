import type { Page, ViewportSize } from 'playwright';
import { clearMetrics, readMetrics, readResources, type ResourceRecord, type ScenarioResult } from './metrics';
import {
  WAIT_INPUTS_ENABLED,
  WAIT_SYNCED,
  REFERENCED_IMAGE_BYTES,
  REMOVED_ROW_IDS,
  countMismatchesScript,
  goHiddenScript,
} from './browser-scripts';

export interface ScenarioOptions {
  page: Page;
  baseUrl: string;
  viewport: ViewportSize;
  volumeId: string;
  backgroundMs: number;
  iterations: number;
  publish: (kind: 'transcripts' | 'pages') => Promise<number>;
  expectedRevision: () => Promise<number>;
  snapshot: () => Promise<{
    revision: number;
    pages: Array<{ pageId: string; ordinal: number; imageId: string }>;
    transcripts: Array<{ entryId: string; pageId: string; text: string; empty: boolean }>;
  }>;
}

async function waitSynced(page: Page, timeoutMs = 4000): Promise<void> {
  await page.waitForFunction(WAIT_SYNCED, undefined, { timeout: timeoutMs });
}

async function goBackgroundAndBack(page: Page, backgroundMs: number): Promise<number> {
  await page.evaluate(goHiddenScript(backgroundMs));
  await page.waitForTimeout(backgroundMs + 50);
  const start = performance.now();
  await waitSynced(page);
  await page.waitForFunction(WAIT_INPUTS_ENABLED, undefined, { timeout: 2000 }).catch(() => undefined);
  return performance.now() - start;
}

function isImageOrTranscript(record: ResourceRecord): boolean {
  if (record.resourceType === 'image') return true;
  return record.url.includes('/delta') || record.url.includes('/transcripts');
}

export async function runScenario(options: ScenarioOptions): Promise<ScenarioResult> {
  const { page } = options;
  const checks: ScenarioResult['checks'] = [];
  const recoverSamples: number[] = [];
  let maxLongTask = 0;
  let maxCls = 0;
  let transferred = 0;
  let referenced = 0;
  let mismatches = 0;
  let deletedImageFetched = false;

  const initialResources = await readResources(page);
  const initialJsCss = initialResources
    .filter((record) => record.url.match(/\.(js|css)(\?|$)/))
    .reduce((sum, record) => sum + record.encoded, 0);

  for (let iteration = 0; iteration < options.iterations; iteration += 1) {
    const kind = iteration % 2 === 0 ? 'transcripts' : 'pages';
    await options.publish(kind);
    await clearMetrics(page);
    const recoverMs = await goBackgroundAndBack(page, options.backgroundMs);
    recoverSamples.push(recoverMs);

    const head = await options.snapshot();
    await page.evaluate((arg) => {
      (window as unknown as { __benchArg: unknown }).__benchArg = arg;
    }, head);
    mismatches += (await page.evaluate(countMismatchesScript())) as number;
    const metrics = await readMetrics(page);
    maxLongTask = Math.max(maxLongTask, metrics.maxLongTask);
    maxCls = Math.max(maxCls, metrics.cls);

    const resources = await readResources(page);
    transferred += resources
      .filter(isImageOrTranscript)
      .reduce((sum, record) => sum + record.encoded, 0);
    referenced += (await page.evaluate(REFERENCED_IMAGE_BYTES)) as number;

    if (kind === 'pages') {
      const deletedIds = (await page.evaluate(REMOVED_ROW_IDS)) as Array<string | null>;
      const fetched = resources.some((record) =>
        deletedIds.some((id) => id !== null && record.url.includes(id)),
      );
      deletedImageFetched = deletedImageFetched || fetched;
    }
  }

  const sorted = [...recoverSamples].sort((a, b) => a - b);
  const p95Index = Math.min(sorted.length - 1, Math.ceil(0.95 * sorted.length) - 1);
  const recoverMsP95 = sorted[Math.max(0, p95Index)];
  const transferRatio = referenced === 0 ? 0 : transferred / referenced;

  checks.push({
    name: '一致性错配为 0',
    ok: mismatches === 0,
    detail: `错配数 ${mismatches}`,
  });
  checks.push({
    name: '传输倍数 ≤ 1.30',
    ok: transferRatio <= 1.3,
    detail: `${transferRatio.toFixed(3)}（传 ${transferred} B / 引用 ${referenced} B）`,
  });
  checks.push({
    name: '恢复 P95 ≤ 800ms',
    ok: recoverMsP95 <= 800,
    detail: `${recoverMsP95.toFixed(1)} ms`,
  });
  checks.push({
    name: '单长任务 ≤ 200ms',
    ok: maxLongTask <= 200,
    detail: `最长 ${maxLongTask.toFixed(1)} ms`,
  });
  checks.push({
    name: '累计布局位移 ≤ 0.02',
    ok: maxCls <= 0.02,
    detail: `CLS ${maxCls.toFixed(4)}`,
  });
  checks.push({
    name: '已删除影像未被取用',
    ok: !deletedImageFetched,
    detail: deletedImageFetched ? '发现删除页请求' : '无删除页请求',
  });

  return {
    name: `${options.volumeId} @ ${options.viewport.width}x${options.viewport.height}`,
    viewport: options.viewport,
    mismatches,
    transferRatio,
    transferredBytes: transferred,
    referencedBytes: referenced,
    recoverMsP95,
    maxLongTask,
    cls: maxCls,
    ttiMs: 0,
    initialJsCssKiB: initialJsCss / 1024,
    deletedImageFetched,
    checks,
  };
}

export type { ScenarioResult };
