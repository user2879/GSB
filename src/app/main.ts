import type { RenderSummary } from './render.js';
import { loadDashboardDataset } from './data.js';
import { renderDashboard } from './render.js';
import '../styles.css';

declare global {
  interface Window {
    __DASHBOARD_METRICS__?: {
      count: number;
      uniqueSourceCount: number;
      emptyCount: number;
      singleTextCount: number;
      duplicateContentCount: number;
      renderedElements: number;
      renderedTextNodes: number;
      lists: number;
      listItems: number;
      tables: number;
      tableCells: number;
      emphasis: number;
      renderMs: number;
      readyMs: number;
      eventAttributes: number;
      activeScripts: number;
      productionReady: boolean;
      layoutMode: 'immediate' | 'progressive';
    };
  }
}

function countUnsafeRuntimeState(): { eventAttributes: number; activeScripts: number } {
  const content = document.querySelectorAll('.condition-content');
  let eventAttributes = 0;
  let activeScripts = 0;
  for (const root of Array.from(content)) {
    for (const node of Array.from(root.querySelectorAll('*'))) {
      for (const attribute of Array.from(node.attributes)) {
        if (attribute.name.toLowerCase().startsWith('on')) eventAttributes += 1;
      }
      const tag = node.localName.toLowerCase();
      if (tag === 'script' || tag === 'iframe' || tag === 'object' || tag === 'embed' || tag === 'link' || tag === 'meta') {
        activeScripts += 1;
      }
    }
  }
  return { eventAttributes, activeScripts };
}

async function boot(): Promise<void> {
  const bootStarted = performance.now();
  if ('scrollRestoration' in history) history.scrollRestoration = 'manual';
  if (location.hash) history.replaceState(null, '', `${location.pathname}${location.search}`);

  const cardsHost = document.querySelector<HTMLElement>('#cards');
  const summaryHost = document.querySelector<HTMLElement>('#summary');
  const loading = document.querySelector<HTMLElement>('#loading');
  if (!cardsHost || !summaryHost) throw new Error('看板挂载点缺失');

  try {
    const dataset = await loadDashboardDataset();
    const dataLoadedAt = performance.now();
    if (dataset.conditions.length === 0) {
      throw new Error('工况语料中没有可显示的条目');
    }
    const corpusLength = dataset.conditions.reduce((sum, condition) => sum + condition.template.length, 0);
    const layoutMode = corpusLength > 900_000 ? 'progressive' : 'immediate';
    document.documentElement.dataset.layoutMode = layoutMode;
    const output = renderDashboard(dataset.conditions, dataset.allowlist, cardsHost, summaryHost);
    const renderedAt = performance.now();
    document.documentElement.dataset.count = String(output.summary.count);
    dataset.conditions.length = 0;
    loading?.remove();
    window.scrollTo(0, 0);

    const runtime = countUnsafeRuntimeState();
    await new Promise<void>((resolve) => {
      requestAnimationFrame(() => {
        const firstFrameAt = performance.now();
        requestAnimationFrame(() => {
          const secondFrameAt = performance.now();
          performance.mark('dashboard-second-frame');
          Object.assign(window, { __DASHBOARD_FRAME_TIMING__: { firstFrameAt, secondFrameAt } });
          resolve();
        });
      });
    });
    const readyMs = performance.now();
    performance.mark('dashboard-interactive');
    const finalSummary: RenderSummary = output.summary;
    window.__DASHBOARD_METRICS__ = {
      count: finalSummary.count,
      uniqueSourceCount: finalSummary.uniqueSourceCount,
      emptyCount: finalSummary.emptyCount,
      singleTextCount: finalSummary.singleTextCount,
      duplicateContentCount: finalSummary.duplicateContentCount,
      renderedElements: finalSummary.renderedElements,
      renderedTextNodes: finalSummary.renderedTextNodes,
      lists: finalSummary.lists,
      listItems: finalSummary.listItems,
      tables: finalSummary.tables,
      tableCells: finalSummary.tableCells,
      emphasis: finalSummary.emphasis,
      renderMs: finalSummary.elapsedMs,
      readyMs,
      eventAttributes: runtime.eventAttributes,
      activeScripts: runtime.activeScripts,
      productionReady: runtime.eventAttributes === 0 && runtime.activeScripts === 0,
      layoutMode,
    };
    Object.assign(window, {
      __DASHBOARD_TIMING__: {
        bootStarted,
        dataLoadedAt,
        renderedAt,
        readyMs,
      },
    });
    document.documentElement.dataset.ready = 'true';
    if (layoutMode === 'progressive') {
      revealProgressiveLayout();
    } else {
      document.documentElement.dataset.layoutSteady = 'true';
    }
  } catch (error) {
    document.documentElement.dataset.error = 'true';
    const message = error instanceof Error ? error.message : '未知载入错误';
    if (loading) loading.textContent = `看板载入失败：${message}`;
    summaryHost.textContent = '未显示任何未经核对的工况内容。';
  }
}

function revealProgressiveLayout(): void {
  const contents = Array.from(document.querySelectorAll<HTMLElement>('.condition-content'));
  let cursor = 0;
  const revealBatch = (): void => {
    const end = Math.min(contents.length, cursor + 8);
    for (; cursor < end; cursor += 1) {
      const content = contents[cursor];
      if (content) content.dataset.layoutState = 'eager';
    }
    if (cursor < contents.length) {
      requestAnimationFrame(revealBatch);
    } else {
      document.documentElement.dataset.layoutSteady = 'true';
    }
  };
  requestAnimationFrame(revealBatch);
}

void boot();
