import './styles.css';
import type { PageRecord, WorkerRequest, WorkerResponse } from './core/protocol';

const PAGE_SIZE = 50;
const DEBOUNCE_MS = 150;

interface StationOption {
  id: number;
  code: string;
  name: string;
  stakeMin: number;
  stakeMax: number;
}

interface ReadyInfo {
  stationCount: number;
  recordCount: number;
  timeMin: number;
  timeMax: number;
  stations: StationOption[];
  fromCache: boolean;
  loadMs: number;
}

interface QueryView {
  queryId: number;
  total: number;
  offset: number;
  filter: FilterState;
}

interface FilterState {
  stationId: number | null;
  stakeMin: number | null;
  stakeMax: number | null;
  timeMin: number | null;
  timeMax: number;
}

interface PerfSamples {
  queryLatencies: number[];
  longTasks: number[];
  ttci: number | null;
}

const $ = <T extends HTMLElement>(id: string): T => {
  const el = document.getElementById(id);
  if (!el) throw new Error(`缺少页面元素：${id}`);
  return el as T;
};

const els = {
  indexState: $<HTMLDivElement>('index-state'),
  coverageBody: $<HTMLDivElement>('coverage-body'),
  form: $<HTMLFormElement>('query-form'),
  stationName: $<HTMLInputElement>('station-name'),
  stationList: $<HTMLDataListElement>('station-list'),
  stakeMin: $<HTMLInputElement>('stake-min'),
  stakeMax: $<HTMLInputElement>('stake-max'),
  timeMin: $<HTMLInputElement>('time-min'),
  timeMax: $<HTMLInputElement>('time-max'),
  submit: $<HTMLButtonElement>('submit-btn'),
  reset: $<HTMLButtonElement>('reset-btn'),
  hint: $<HTMLParagraphElement>('form-hint'),
  loading: $<HTMLDivElement>('status-loading'),
  empty: $<HTMLDivElement>('status-empty'),
  emptyExplain: $<HTMLParagraphElement>('empty-explain'),
  errorBox: $<HTMLDivElement>('status-error'),
  errorText: $<HTMLParagraphElement>('error-text'),
  tableWrap: $<HTMLDivElement>('table-wrap'),
  resultBody: $<HTMLTableSectionElement>('result-body'),
  summary: $<HTMLDivElement>('result-summary'),
  pager: $<HTMLElement>('pager'),
  prev: $<HTMLButtonElement>('prev-page'),
  next: $<HTMLButtonElement>('next-page'),
  pageInfo: $<HTMLSpanElement>('page-info'),
};

const perf: PerfSamples = { queryLatencies: [], longTasks: [], ttci: null };
const longTaskObserver = new PerformanceObserver((list) => {
  for (const entry of list.getEntries()) {
    perf.longTasks.push(entry.duration);
  }
});
longTaskObserver.observe({ entryTypes: ['longtask'] });

function formatEpoch(epochSeconds: number): string {
  // 监测记录按本地时区呈现，datetime-local 与表格统一使用 UTC+8 语义。
  return new Date(epochSeconds * 1000).toLocaleString('zh-CN', { hour12: false });
}

function pad2(value: number): string {
  return String(value).padStart(2, '0');
}

function toInputValue(epochSeconds: number): string {
  const d = new Date(epochSeconds * 1000);
  return (
    `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}` +
    `T${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`
  );
}

function parseInputTime(value: string): number | null {
  if (!value) return null;
  const t = new Date(value).getTime();
  return Number.isNaN(t) ? null : Math.floor(t / 1000);
}

let ready: ReadyInfo | null = null;
let currentView: QueryView | null = null;
let nextQueryId = 1;
let debounceTimer: ReturnType<typeof setTimeout> | null = null;

function buildQueryMessage(
  queryId: number,
  f: { stationId: number | null; stakeMin: number | null; stakeMax: number | null;
       timeMin: number | null; timeMax: number | null },
): WorkerRequest {
  return {
    kind: 'query',
    queryId,
    hasStation: f.stationId !== null,
    stationId: f.stationId ?? 0,
    hasStakeMin: f.stakeMin !== null,
    stakeMin: f.stakeMin ?? 0,
    hasStakeMax: f.stakeMax !== null,
    stakeMax: f.stakeMax ?? 0,
    hasTimeMin: f.timeMin !== null,
    timeMin: f.timeMin ?? 0,
    hasTimeMax: f.timeMax !== null,
    timeMax: f.timeMax ?? 0,
  };
}

let activeQueryToken: { queryId: number; startedAt: number } | null = null;
let lastPageRecords: PageRecord[] = [];
const pendingTestQueries = new Map<number, {
  resolve: (value: { total: number; latencyMs: number }) => void;
  startedAt: number;
  awaitingPage: boolean;
}>();
const worker = new Worker(new URL('./worker/search.worker.ts', import.meta.url), { type: 'module' });

function setIndexState(text: string, cls: '' | 'ready' | 'error'): void {
  els.indexState.textContent = text;
  els.indexState.className = cls ? `index-state ${cls}` : 'index-state';
}

function renderCoverage(info: ReadyInfo): void {
  const chips = info.stations
    .map((s) => `<span class="station-chip">${s.code} ${escapeHtml(s.name)}</span>`)
    .join('');
  els.coverageBody.innerHTML = `
    <div class="coverage-meta">
      <span>已覆盖站点：<strong>${info.stationCount}</strong> 个</span>
      <span>已收录记录：<strong>${info.recordCount.toLocaleString('zh-CN')}</strong> 条</span>
      <span>记录时间范围：<strong>${formatEpoch(info.timeMin)}</strong> 至 <strong>${formatEpoch(info.timeMax)}</strong></span>
      <span>索引来源：<strong>${info.fromCache ? 'IndexedDB 本地缓存' : '静态数据文件（已写入本地缓存）'}</strong></span>
    </div>
    <p class="muted">若查询时间窗落在上述范围之外或站点未列出，说明该段记录尚未同步进本地索引；范围之内无命中才表示该时间窗确实没有记录。</p>
    <div class="station-chips">${chips}</div>`;
  els.stationList.innerHTML = info.stations
    .map((s) => `<option value="${escapeHtml(s.name)}"></option>`)
    .join('');
  els.timeMin.min = toInputValue(info.timeMin);
  els.timeMin.max = toInputValue(info.timeMax);
  els.timeMax.min = toInputValue(info.timeMin);
  els.timeMax.max = toInputValue(info.timeMax);
}

function escapeHtml(raw: string): string {
  return raw
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function showState(which: 'loading' | 'empty' | 'error' | 'table' | 'none'): void {
  els.loading.hidden = which !== 'loading';
  els.empty.hidden = which !== 'empty';
  els.errorBox.hidden = which !== 'error';
  els.tableWrap.hidden = which !== 'table';
  els.pager.hidden = which !== 'table';
  if (which !== 'table') {
    els.summary.textContent = '';
    // 离开表格视图必须清空旧行，避免空查询仍显示上一次的命中。
    els.resultBody.innerHTML = '';
    lastPageRecords = [];
  }
}

function readFilter(): { filter: FilterState | null; error: string } {
  const name = els.stationName.value.trim();
  let stationId: number | null = null;
  if (name && ready) {
    const matched = ready.stations.find((s) => s.name === name);
    if (!matched) {
      return { filter: null, error: `本地索引中不存在名为「${name}」的站点，请按首页列出的站名原文字面输入。` };
    }
    stationId = matched.id;
  }
  const stakeMin = els.stakeMin.value === '' ? null : Number(els.stakeMin.value);
  const stakeMax = els.stakeMax.value === '' ? null : Number(els.stakeMax.value);
  if ((stakeMin !== null && Number.isNaN(stakeMin)) || (stakeMax !== null && Number.isNaN(stakeMax))) {
    return { filter: null, error: '桩号需为数字（米）。' };
  }
  if (stakeMin !== null && stakeMax !== null && stakeMin > stakeMax) {
    return { filter: null, error: '桩号下限不能大于上限。' };
  }
  const timeMin = parseInputTime(els.timeMin.value);
  const timeMax = parseInputTime(els.timeMax.value);
  if ((els.timeMin.value && timeMin === null) || (els.timeMax.value && timeMax === null)) {
    return { filter: null, error: '时间窗格式无效。' };
  }
  if (timeMin !== null && timeMax !== null && timeMin > timeMax) {
    return { filter: null, error: '时间窗起点不能晚于终点。' };
  }
  return {
    filter: { stationId, stakeMin, stakeMax, timeMin, timeMax: timeMax ?? Number.MAX_SAFE_INTEGER },
    error: '',
  };
}

function postToWorker(message: WorkerRequest): void {
  worker.postMessage(message);
}

function submitQuery(): void {
  if (!ready) return;
  const { filter, error } = readFilter();
  els.hint.textContent = error;
  if (!filter) return;
  const queryId = nextQueryId++;
  showState('loading');
  const startedAt = performance.now();
  activeQueryToken = { queryId, startedAt };
  postToWorker(buildQueryMessage(queryId, {
    stationId: filter.stationId,
    stakeMin: filter.stakeMin,
    stakeMax: filter.stakeMax,
    timeMin: filter.timeMin,
    timeMax: filter.timeMax === Number.MAX_SAFE_INTEGER ? null : filter.timeMax,
  }));
  currentView = { queryId, total: -1, offset: 0, filter };
}

function scheduleQuery(): void {
  if (debounceTimer) clearTimeout(debounceTimer);
  debounceTimer = setTimeout(() => {
    debounceTimer = null;
    submitQuery();
  }, DEBOUNCE_MS);
}

function renderRecords(records: PageRecord[]): void {
  lastPageRecords = records;
  const rows = records
    .map((r) => {
      const gate = Number.isNaN(r.gate)
        ? '<span class="gate-missing">缺失（未上报开度）</span>'
        : r.gate.toFixed(2);
      return `<tr>
        <td data-label="站点编号">${escapeHtml(r.code)}</td>
        <td data-label="中文站名">${escapeHtml(r.name)}</td>
        <td data-label="桩号（米）">${r.stake.toFixed(2)}</td>
        <td data-label="观测时刻">${formatEpoch(r.time)}<span class="muted"> · #${r.seq}</span></td>
        <td data-label="水位（米）">${r.water.toFixed(2)}</td>
        <td data-label="闸门开度（米）">${gate}</td>
      </tr>`;
    })
    .join('');
  els.resultBody.innerHTML = rows;
}

function updatePager(view: QueryView): void {
  const pages = Math.max(1, Math.ceil(view.total / PAGE_SIZE));
  const pageNo = Math.floor(view.offset / PAGE_SIZE) + 1;
  els.pageInfo.textContent = `第 ${pageNo} / ${pages} 页 · 共 ${view.total.toLocaleString('zh-CN')} 条`;
  els.prev.disabled = view.offset === 0;
  els.next.disabled = view.offset + PAGE_SIZE >= view.total;
}

function explainEmpty(view: QueryView): string {
  if (!ready) return '';
  const f = view.filter;
  const outsideTime =
    (f.timeMin !== null && f.timeMin > ready.timeMax) ||
    (f.timeMax !== null && f.timeMax < ready.timeMin);
  const unknownStation = f.stationId !== null && !ready.stations.some((s) => s.id === f.stationId);
  if (unknownStation) {
    return '该站点尚未同步进本地索引（首页站点清单中没有它），请先确认索引覆盖范围。';
  }
  if (outsideTime) {
    return `查询时间窗位于本地索引覆盖范围（${formatEpoch(ready.timeMin)} 至 ${formatEpoch(
      ready.timeMax,
    )}）之外，属于「尚未同步」而非已确认无记录。`;
  }
  return '查询条件落在本地索引已覆盖范围内，但该时间窗/区间确实没有任何记录。';
}

function handleWorkerMessage(message: WorkerResponse): void {
  if (message.kind === 'ready') {
    ready = {
      stationCount: message.stationCount,
      recordCount: message.recordCount,
      timeMin: message.timeMin,
      timeMax: message.timeMax,
      stations: message.stations,
      fromCache: message.fromCache,
      loadMs: message.loadMs,
    };
    renderCoverage(ready);
    setIndexState(
      `本地索引就绪：${message.recordCount.toLocaleString('zh-CN')} 条记录（装载耗时 ${message.loadMs.toFixed(
        0,
      )} ms）`,
      'ready',
    );
    els.submit.disabled = false;
    els.reset.disabled = false;
    perf.ttci = performance.now();
    window.__ttci = perf.ttci;
    showState('none');
    return;
  }
  if (message.kind === 'load-error') {
    setIndexState('本地索引装载失败', 'error');
    els.errorText.textContent = message.message;
    showState('error');
    return;
  }
  if (!currentView) return;
  if (message.kind === 'query-result') {
    if (message.queryId !== currentView.queryId) return;
    const latency = activeQueryToken && activeQueryToken.queryId === message.queryId
      ? performance.now() - activeQueryToken.startedAt
      : message.elapsedMs;
    perf.queryLatencies.push(latency);
    const pending = pendingTestQueries.get(message.queryId);
    if (pending && message.total === 0) {
      pendingTestQueries.delete(message.queryId);
      pending.resolve({ total: message.total, latencyMs: latency });
    } else if (pending) {
      pending.awaitingPage = true;
    }
    currentView.total = message.total;
    if (message.total === 0) {
      els.emptyExplain.textContent = explainEmpty(currentView);
      showState('empty');
      return;
    }
    showState('table');
    updatePager(currentView);
    postToWorker({ kind: 'page', queryId: currentView.queryId, offset: 0, limit: PAGE_SIZE });
    return;
  }
  if (message.kind === 'page-result') {
    if (!currentView || message.queryId !== currentView.queryId) return;
    currentView.offset = message.offset;
    renderRecords(message.records);
    updatePager(currentView);
    els.summary.textContent = `本次命中 ${currentView.total.toLocaleString('zh-CN')} 条，按观测时刻与同秒上报先后排列`;
    const pending = pendingTestQueries.get(message.queryId);
    if (pending && pending.awaitingPage && message.offset === 0) {
      pendingTestQueries.delete(message.queryId);
      pending.resolve({ total: currentView.total, latencyMs: performance.now() - pending.startedAt });
    }
  }
}

worker.onmessage = (event: MessageEvent<WorkerResponse>) => handleWorkerMessage(event.data);
worker.onerror = (event) => {
  els.errorText.textContent = `检索线程异常：${event.message}`;
  showState('error');
};

declare global {
  interface Window {
    __ttci?: number;
    __perf?: PerfSamples;
    __runQuery?: (filter: {
      stationId: number | null;
      stakeMin: number | null;
      stakeMax: number | null;
      timeMin: number | null;
      timeMax: number | null;
    }) => Promise<{ total: number; latencyMs: number }>;
    __getPage?: () => PageRecord[];
    __ready?: () => ReadyInfo | null;
  }
}

function resetForm(): void {
  els.form.reset();
  els.hint.textContent = '';
  currentView = null;
  showState('none');
}

function bindEvents(): void {
  els.form.addEventListener('submit', (event) => {
    event.preventDefault();
    if (debounceTimer) {
      clearTimeout(debounceTimer);
      debounceTimer = null;
    }
    submitQuery();
  });
  els.reset.addEventListener('click', resetForm);
  for (const input of [els.stationName, els.stakeMin, els.stakeMax, els.timeMin, els.timeMax]) {
    input.addEventListener('input', () => scheduleQuery());
  }
  els.prev.addEventListener('click', () => {
    if (!currentView || currentView.offset === 0) return;
    const offset = Math.max(0, currentView.offset - PAGE_SIZE);
    postToWorker({ kind: 'page', queryId: currentView.queryId, offset, limit: PAGE_SIZE });
  });
  els.next.addEventListener('click', () => {
    if (!currentView) return;
    const offset = currentView.offset + PAGE_SIZE;
    if (offset >= currentView.total) return;
    postToWorker({ kind: 'page', queryId: currentView.queryId, offset, limit: PAGE_SIZE });
  });
}

function currentDataset(): string {
  const params = new URLSearchParams(location.search);
  return params.get('d') === '600k' ? '600k' : '200k';
}

function boot(): void {
  bindEvents();
  const dataset = currentDataset();
  // Worker 内的 import.meta.url 指向 assets 目录，数据路径必须基于文档地址解析。
  const base = new URL(`${import.meta.env.BASE_URL}data/${dataset}/`, document.baseURI).href;
  postToWorker({
    kind: 'load',
    dataset,
    dataUrl: `${base}records.dfkd`,
    metaUrl: `${base}meta.json`,
  });

  // 供自动化验收使用的最小调试面，不参与首屏渲染路径。
  window.__perf = perf;
  window.__ready = () => ready;
  window.__getPage = () => lastPageRecords.slice();
  window.__runQuery = (filter) =>
    new Promise((resolve, reject) => {
      if (!ready) {
        reject(new Error('索引未就绪'));
        return;
      }
      const queryId = nextQueryId++;
      const startedAt = performance.now();
      pendingTestQueries.set(queryId, { resolve, startedAt, awaitingPage: false });
      const normalized: FilterState = {
        stationId: filter.stationId,
        stakeMin: filter.stakeMin,
        stakeMax: filter.stakeMax,
        timeMin: filter.timeMin,
        timeMax: filter.timeMax ?? Number.MAX_SAFE_INTEGER,
      };
      showState('loading');
      currentView = { queryId, total: -1, offset: 0, filter: normalized };
      activeQueryToken = { queryId, startedAt };
      postToWorker(buildQueryMessage(queryId, {
        stationId: filter.stationId,
        stakeMin: filter.stakeMin,
        stakeMax: filter.stakeMax,
        timeMin: filter.timeMin,
        timeMax: filter.timeMax,
      }));
    });

  // 尽早注册 SW，使其能拦截同页后续资源请求并写入离线缓存。
  if ('serviceWorker' in navigator) {
    const swUrl = new URL(`${import.meta.env.BASE_URL}sw.js`, document.baseURI).href;
    navigator.serviceWorker.register(swUrl).catch(() => undefined);
  }
}

boot();
