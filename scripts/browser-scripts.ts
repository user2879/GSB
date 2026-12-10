export const INIT_INSTRUMENTATION = String.raw`
(() => {
  const collected = {
    resources: {},
    longTasks: [],
    clsValue: 0,
  };
  window.__bench = collected;

  new PerformanceObserver((list) => {
    for (const entry of list.getEntries()) {
      collected.longTasks.push(entry.duration);
    }
  }).observe({ entryTypes: ['longtask'] });

  new PerformanceObserver((list) => {
    for (const entry of list.getEntries()) {
      if (!entry.hadRecentInput) collected.clsValue += entry.value;
    }
  }).observe({ entryTypes: ['layout-shift'] });

  const origFetch = window.fetch.bind(window);
  window.fetch = async (input, init) => {
    const response = await origFetch(input, init);
    try {
      const url = typeof input === 'string' ? input : input instanceof URL ? input.href : input.url;
      const buffer = await response.clone().arrayBuffer();
      const previous = collected.resources[url] || {
        encoded: 0,
        fromCache: false,
        status: response.status,
        type: 'fetch',
      };
      previous.encoded += buffer.byteLength;
      previous.fromCache = previous.fromCache || response.status === 304;
      collected.resources[url] = previous;
    } catch (e) {}
    return response;
  };
})();
`;

export const READ_METRICS = String.raw`
(() => {
  const bench = window.__bench;
  return {
    longTasks: bench.longTasks.length,
    maxLongTask: bench.longTasks.reduce((max, value) => Math.max(max, value), 0),
    cls: bench.clsValue,
  };
})();
`;

export const READ_RESOURCES = String.raw`
(() => {
  const bench = window.__bench;
  return Object.entries(bench.resources).map(([url, value]) => ({
    url,
    status: value.status,
    resourceType: value.type,
    encoded: value.encoded,
    fromCache: value.fromCache,
  }));
})();
`;

export const CLEAR_METRICS = String.raw`
(() => {
  const bench = window.__bench;
  bench.resources = {};
  bench.longTasks = [];
  bench.clsValue = 0;
})();
`;

export const WAIT_SYNCED = String.raw`
(() => {
  const badge = document.querySelector('[data-testid="sync-badge"]');
  return !!(badge && badge.textContent && badge.textContent.indexOf('已与当前修订核对') !== -1);
})();
`;

export const WAIT_INPUTS_ENABLED = String.raw`
(() => {
  const inputs = document.querySelectorAll('[data-testid="transcript-input"]');
  if (inputs.length === 0) return true;
  return !document.querySelector('[data-testid="transcript-input"][disabled]');
})();
`;

export function goHiddenScript(backgroundMs: number): string {
  return String.raw`
(() => {
  const ms = ${backgroundMs};
  Object.defineProperty(document, 'visibilityState', {
    configurable: true,
    get: () => 'hidden',
  });
  document.dispatchEvent(new Event('visibilitychange'));
  window.__hiddenAt = Date.now();
  setTimeout(() => {
    Object.defineProperty(document, 'visibilityState', {
      configurable: true,
      get: () => 'visible',
    });
    document.dispatchEvent(new Event('visibilitychange'));
  }, ms);
})();
`;
}

export function countMismatchesScript(): string {
  return String.raw`
(() => {
  const head = window.__benchArg;
  let mismatches = 0;
  const appState = window.__appState;
  const view = appState.getView();
  const snapshot = view && view.snapshot;
  const shownRevision = snapshot ? snapshot.revision : NaN;
  if (shownRevision !== head.revision) mismatches += 1;

  const expectedIds = new Set(head.pages.map((page) => page.pageId));
  const shownIds = new Set(snapshot ? snapshot.pages.map((page) => page.pageId) : []);
  for (const id of expectedIds) if (!shownIds.has(id)) mismatches += 1;
  for (const id of shownIds) if (!expectedIds.has(id)) mismatches += 1;

  const shownTexts = snapshot
    ? snapshot.transcripts.map((entry) => entry.text)
    : [];
  const expectedTexts = head.transcripts
    .filter((entry) => shownIds.has(entry.pageId))
    .map((entry) => entry.text);
  for (const text of expectedTexts) {
    if (shownTexts.indexOf(text) === -1) mismatches += 1;
  }
  const expectedEntryIds = new Set(head.transcripts.map((entry) => entry.entryId));
  const shownEntryIds = new Set(snapshot ? snapshot.transcripts.map((entry) => entry.entryId) : []);
  for (const id of expectedEntryIds) if (!shownEntryIds.has(id)) mismatches += 1;
  return mismatches;
})();
`;
}

export const REFERENCED_IMAGE_BYTES = String.raw`
(async () => {
  const image = document.querySelector('[data-testid="page-image"]');
  if (!image || !image.src) return 0;
  const head = await fetch(image.src, { method: 'HEAD' });
  return Number(head.headers.get('content-length') || 0);
})();
`;

export const REMOVED_ROW_IDS = String.raw`
(() => Array.from(document.querySelectorAll('[data-testid="removed-page-row"]')).map((row) =>
  row.getAttribute('data-page-id'),
))();
`;
