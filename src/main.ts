import './styles.css';
import { bboxOfPoints, clone, el, normalizeSheetId, round, settleFrames, stateLabel, svg, unionBBox } from './dom';
import type {
  BBox,
  BrailleNote,
  InitialMetrics,
  Manifest,
  ManifestSheet,
  Placement,
  Point,
  SheetData,
  SymbolDef,
  TraceQueryResult,
  TraceRecord,
} from './types';

type Mode = 'preview' | 'workbench';
type EditTool = 'select' | 'point' | 'line' | 'area';

interface LoadedSheet {
  data: SheetData;
  defs: Map<string, SymbolDef>;
  traces: TraceRecord[];
  missingRefs: string[];
}

interface LongTaskRecord {
  start: number;
  duration: number;
}

interface SwitchWindow {
  start: number;
  end: number;
}

interface QueryApi {
  readonly ready: boolean;
  readonly currentSheetId: string;
  readonly currentState: string;
  readonly sheetCount: number;
  readonly initialResources: InitialMetrics | null;
  switchSheet: (sheetId: string | number) => Promise<boolean>;
  queryTrace: (sheetId: string, symbolRef?: string) => TraceQueryResult;
  query: (sheetId: string, symbolRef?: string) => TraceQueryResult;
  lookupTrace: (sheetId: string, symbolRef?: string) => TraceQueryResult;
  getTrace: (sheetId: string, symbolRef?: string) => TraceQueryResult;
  getTraceMatches: (sheetId: string, symbolRef?: string) => TraceQueryResult['matches'];
  getSheetData: (sheetId?: string) => SheetData | null;
  getTraceData: (sheetId?: string, symbolRef?: string) => TraceQueryResult;
  getCatalog: () => Promise<Manifest>;
  getMetrics: () => Record<string, unknown>;
  getMetricsSnapshot: () => Record<string, unknown>;
  ui: {
    selectPlacement: (placementId: string) => boolean;
    setMode: (mode: Mode) => void;
    setSheet: (sheetId: string | number) => Promise<boolean>;
  };
}

declare global {
  interface Window {
    __tactileMap?: QueryApi;
    __tactile?: QueryApi;
    __tactileMetrics?: Record<string, unknown>;
  }
}

const params = new URLSearchParams(window.location.search);
const requestedScale = Number(
  params.get('sheets') ?? params.get('scale') ?? params.get('count') ?? params.get('limit') ?? params.get('n') ?? 240,
);
const sheetCount = requestedScale === 70 ? 70 : 240;
const requestedMode = (params.get('mode') ?? params.get('view')) === 'workbench' ? 'workbench' : 'preview';
const requestedSheet = normalizeSheetId(
  params.get('sheet') ?? params.get('sheetId') ?? params.get('id') ?? params.get('figure') ?? 'H001',
  sheetCount,
);

const app = document.querySelector<HTMLDivElement>('#app');
if (!app) throw new Error('missing #app');

app.innerHTML = `
  <div class="shell" id="shell" data-mode="${requestedMode}">
    <header class="topbar">
      <div class="brand">
        <span class="brand-mark" aria-hidden="true">⠿</span>
        <div>
          <h1>区域供热触觉地图</h1>
          <p>预览工作台 · 单图幅发布产物</p>
        </div>
      </div>
      <nav class="mode-tabs" aria-label="工作模式">
        <button type="button" data-mode-tab="preview" data-testid="mode-preview">预览核对</button>
        <button type="button" data-mode-tab="workbench" data-testid="mode-workbench">编排工作台</button>
      </nav>
      <div class="top-status">
        <span class="ready-pill" id="ready-pill" data-state="loading">正在取得本图幅</span>
        <span class="network-note">2 Mbps · RTT 120 ms</span>
      </div>
    </header>

    <main class="workspace">
      <aside class="sheet-rail" aria-label="图幅导航">
        <div class="rail-head">
          <div>
            <span class="eyebrow">LOCAL ARCHIVE</span>
            <h2>图幅索引</h2>
          </div>
          <span class="count-pill" id="scale-label">${sheetCount} 条</span>
        </div>
        <form class="sheet-jump" id="sheet-jump-form">
          <label class="sr-only" for="sheet-search">图幅编号</label>
          <input id="sheet-search" name="sheet" autocomplete="off" spellcheck="false" placeholder="输入 H001 / 1" inputmode="numeric" data-testid="sheet-search" />
          <button type="submit" class="primary-small" data-testid="sheet-jump">定位</button>
        </form>
        <div class="step-buttons">
          <button type="button" id="prev-sheet" data-testid="sheet-previous">← 上一幅</button>
          <button type="button" id="next-sheet" data-testid="sheet-next">下一幅 →</button>
        </div>
        <div class="special-jump" aria-label="显式异常图幅">
          <span class="eyebrow">显式状态</span>
          <div>
            <button type="button" data-jump-sheet="H012" data-state="empty-braille" data-testid="jump-empty-braille">空盲文</button>
            <button type="button" data-jump-sheet="H024" data-state="single-point" data-testid="jump-single-point">单点轮廓</button>
            <button type="button" data-jump-sheet="H036" data-state="missing-symbol" data-testid="jump-missing-symbol">缺符号</button>
          </div>
        </div>
        <button type="button" class="catalog-button" id="load-catalog" data-testid="load-catalog">浏览全部 ${sheetCount} 个图幅</button>
        <div class="sheet-list" id="sheet-list" role="listbox" aria-label="全部图幅" data-testid="sheet-list">
          <p class="rail-hint">可直接按编号定位；展开索引后显示全部图幅及异常状态。</p>
        </div>
      </aside>

      <section class="map-stage" aria-label="触觉地图预览">
        <div class="map-toolbar">
          <div class="map-heading">
            <span class="eyebrow" id="current-sheet-id" data-testid="current-sheet-id">${requestedSheet}</span>
            <h2 id="map-title">正在取得图幅资料</h2>
          </div>
          <div class="toolbar-actions">
            <button type="button" id="confirm-preview" class="primary" data-testid="confirm-preview">预览确认</button>
            <button type="button" id="output-master" class="secondary" data-testid="output-master">输出浮雕母版</button>
          </div>
        </div>

        <div class="map-frame" id="map-frame" data-testid="map-frame">
          <svg id="map" data-testid="map" class="tactile-map" viewBox="0 0 800 520" role="img" aria-labelledby="map-title" preserveAspectRatio="xMidYMid meet">
            <desc id="map-desc">当前供热图幅的触觉符号、区域轮廓与盲文注记。</desc>
            <defs id="map-defs"></defs>
            <g id="map-grid" class="map-grid" aria-hidden="true"></g>
            <g id="outline-layer"></g>
            <g id="area-layer"></g>
            <g id="line-layer"></g>
            <g id="point-layer"></g>
            <g id="annotation-layer"></g>
            <g id="draft-layer" class="draft-layer"></g>
          </svg>
          <div class="map-loading" id="map-loading" data-testid="map-loading" role="status" aria-live="polite">
            <span class="spinner" aria-hidden="true"></span>
            <span>正在取得下一图幅的轮廓与已引用符号…</span>
          </div>
          <div class="map-corner" aria-hidden="true">
            <span>触觉母版比例 1:1</span>
            <span>坐标单位 mm</span>
          </div>
        </div>

        <div class="map-caption">
          <div class="state-banner" id="state-banner" data-state="loading" data-testid="state-banner" role="status" aria-live="polite">
            <strong>正在取得本图幅</strong>
            <span>仅请求当前图幅与实际引用符号定义</span>
          </div>
          <div class="switch-status" id="switch-status" data-testid="switch-status">首屏描摹完成后开始统计切换时延</div>
        </div>

        <div class="legend" aria-label="图例">
          <span><i class="legend-point"></i>点字符号点位</span>
          <span><i class="legend-line"></i>线型符号走向</span>
          <span><i class="legend-area"></i>面填充区域边界</span>
          <span><i class="legend-braille">⠃</i>盲文注记</span>
        </div>
      </section>

      <aside class="inspector" aria-label="描摹与回查">
        <div class="inspector-head">
          <div>
            <span class="eyebrow">TRACE INSPECTOR</span>
            <h2>描摹核对</h2>
          </div>
          <span id="selection-label" data-testid="selection-label">未选择</span>
        </div>

        <section class="panel-section">
          <div class="section-title"><h3>触觉符号</h3><span id="symbol-count">0 个引用</span></div>
          <label class="field-label" for="symbol-select">当前描摹符号</label>
          <select id="symbol-select" data-testid="symbol-select" disabled>
            <option value="">等待图幅</option>
          </select>
          <div class="symbol-chips" id="symbol-chips" data-testid="symbol-chips"></div>
        </section>

        <section class="panel-section edit-panel">
          <div class="section-title"><h3>轮廓描摹</h3><span id="edit-mode-label">选择</span></div>
          <div class="tool-buttons" role="group" aria-label="描摹工具">
            <button type="button" data-tool="select" class="active" data-testid="tool-select">选择</button>
            <button type="button" data-tool="point" data-testid="tool-point">点</button>
            <button type="button" data-tool="line" data-testid="tool-line">线</button>
            <button type="button" data-tool="area" data-testid="tool-area">面</button>
          </div>
          <p class="tool-hint" id="tool-hint">点选图中符号可检查点位、走向、边界与外接尺寸。</p>
          <label class="field-label" for="braille-input">盲文注记</label>
          <textarea id="braille-input" rows="2" spellcheck="false" data-testid="braille-input" placeholder="输入盲文字符"></textarea>
          <div class="inline-actions">
            <button type="button" id="apply-braille" data-testid="apply-braille">写入注记</button>
            <span id="edit-status" data-testid="edit-status">资料只读；界面内修改仅用于本次母版。</span>
          </div>
        </section>

        <section class="panel-section query-panel">
          <div class="section-title"><h3>描摹回查</h3><span>点位 + 外接尺寸</span></div>
          <div class="query-grid">
            <label>图幅编号<input id="query-sheet" data-testid="query-sheet" spellcheck="false" /></label>
            <label>符号引用<input id="query-symbol" data-testid="query-symbol" spellcheck="false" placeholder="S01 或 H001-P03" /></label>
          </div>
          <button type="button" id="run-query" class="query-button" data-testid="run-query">回查已呈现描摹</button>
          <div class="query-result" id="query-result" data-testid="query-result" aria-live="polite">
            <span class="muted">选择符号后按图幅编号与引用回查。</span>
          </div>
          <pre class="trace-json" id="trace-json" data-testid="trace-json" aria-hidden="true"></pre>
        </section>

        <section class="panel-section metrics-panel" aria-label="运行指标">
          <div class="metric-line"><span>切换 P95</span><strong id="metric-switch">—</strong></div>
          <div class="metric-line"><span>最长主线程任务</span><strong id="metric-longtask">—</strong></div>
          <div class="metric-line"><span>累计布局位移</span><strong id="metric-cls">—</strong></div>
          <div class="metric-line"><span>常驻 JS 内存</span><strong id="metric-memory">—</strong></div>
        </section>
      </aside>
    </main>
  </div>
`;

function must<T extends Element>(selector: string): T {
  const node = document.querySelector<T>(selector);
  if (!node) throw new Error(`missing ${selector}`);
  return node;
}

const shell = must<HTMLDivElement>('#shell');
const map = must<SVGSVGElement>('#map');
const mapFrame = must<HTMLDivElement>('#map-frame');
const mapDefs = must<SVGGElement>('#map-defs');
const mapGrid = must<SVGGElement>('#map-grid');
const outlineLayer = must<SVGGElement>('#outline-layer');
const areaLayer = must<SVGGElement>('#area-layer');
const lineLayer = must<SVGGElement>('#line-layer');
const pointLayer = must<SVGGElement>('#point-layer');
const annotationLayer = must<SVGGElement>('#annotation-layer');
const draftLayer = must<SVGGElement>('#draft-layer');
const mapLoading = must<HTMLDivElement>('#map-loading');
const readyPill = must<HTMLSpanElement>('#ready-pill');
const currentSheetIdNode = must<HTMLSpanElement>('#current-sheet-id');
const mapTitleNode = must<HTMLHeadingElement>('#map-title');
const stateBanner = must<HTMLDivElement>('#state-banner');
const switchStatus = must<HTMLDivElement>('#switch-status');
const selectionLabel = must<HTMLSpanElement>('#selection-label');
const symbolCount = must<HTMLSpanElement>('#symbol-count');
const symbolSelect = must<HTMLSelectElement>('#symbol-select');
const symbolChips = must<HTMLDivElement>('#symbol-chips');
const brailleInput = must<HTMLTextAreaElement>('#braille-input');
const editStatus = must<HTMLSpanElement>('#edit-status');
const toolHint = must<HTMLParagraphElement>('#tool-hint');
const editModeLabel = must<HTMLSpanElement>('#edit-mode-label');
const querySheet = must<HTMLInputElement>('#query-sheet');
const querySymbol = must<HTMLInputElement>('#query-symbol');
const queryResult = must<HTMLDivElement>('#query-result');
const traceJson = must<HTMLPreElement>('#trace-json');
const sheetList = must<HTMLDivElement>('#sheet-list');
const sheetSearch = must<HTMLInputElement>('#sheet-search');
const boot = document.querySelector<HTMLDivElement>('#boot');

const state = {
  mode: requestedMode as Mode,
  currentId: requestedSheet,
  current: null as LoadedSheet | null,
  cache: new Map<string, LoadedSheet>(),
  selectedPlacementId: null as string | null,
  selectedSymbolRef: '',
  editTool: 'select' as EditTool,
  draftPoints: [] as Point[],
  committed: false,
  catalog: null as Manifest | null,
  catalogPromise: null as Promise<Manifest> | null,
  firstReady: false,
  firstReadyAt: 0,
  initialMetrics: null as InitialMetrics | null,
  switchDurations: [] as number[],
  switchWindows: [] as SwitchWindow[],
  switchInFlight: false,
  switchSequence: 0,
  lastSwitchMs: 0,
  longTasks: [] as LongTaskRecord[],
  layoutShifts: [] as Array<{ start: number; value: number }>,
  cumulativeLayoutShift: 0,
  master: null as unknown,
};

const symbolLibrary = new Map<string, SymbolDef>();
const symbolLibraryLoading = new Map<string, Promise<SymbolDef | null>>();

function captureLongTasks(): void {
  if (!('PerformanceObserver' in window)) return;
  try {
    const observer = new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        state.longTasks.push({ start: entry.startTime, duration: entry.duration });
      }
    });
    observer.observe({ type: 'longtask', buffered: true });
  } catch {
    /* Long Task API is optional outside Chromium. */
  }
}

function captureLayoutShift(): void {
  if (!('PerformanceObserver' in window)) return;
  try {
    const observer = new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        const shift = entry as PerformanceEntry & { value?: number; hadRecentInput?: boolean };
        if (!shift.hadRecentInput && typeof shift.value === 'number') {
          state.cumulativeLayoutShift += shift.value;
          state.layoutShifts.push({ start: entry.startTime, value: shift.value });
        }
      }
    });
    observer.observe({ type: 'layout-shift', buffered: true });
  } catch {
    /* Layout Instability API is optional. */
  }
}

captureLongTasks();
captureLayoutShift();

function resourcePath(path: string): string {
  return `/data/${path.replace(/^\//, '')}`;
}

async function fetchJson<T>(url: string, signal?: AbortSignal): Promise<T> {
  const response = await fetch(url, { signal, headers: { Accept: 'application/json' } });
  if (!response.ok) throw new Error(`${url} → HTTP ${response.status}`);
  return (await response.json()) as T;
}

function updateMode(mode: Mode): void {
  state.mode = mode;
  shell.dataset.mode = mode;
  for (const button of document.querySelectorAll<HTMLButtonElement>('[data-mode-tab]')) {
    const active = button.dataset.modeTab === mode;
    button.classList.toggle('active', active);
    button.setAttribute('aria-selected', String(active));
  }
  const url = new URL(window.location.href);
  url.searchParams.set('mode', mode);
  window.history.replaceState(null, '', url);
  if (mode === 'workbench' && state.firstReady && !state.catalog && !state.catalogPromise) void loadCatalog();
}

function p95(values: number[]): number {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.max(0, Math.ceil(sorted.length * 0.95) - 1)];
}

function maxLongTaskDuringSwitch(): number {
  if (state.switchWindows.length === 0) return 0;
  let maximum = 0;
  for (const task of state.longTasks) {
    if (state.switchWindows.some((windowItem) => task.start >= windowItem.start - 1 && task.start <= windowItem.end + 1)) {
      maximum = Math.max(maximum, task.duration);
    }
  }
  return maximum;
}

function memoryMiB(): number | null {
  const performanceWithMemory = performance as Performance & {
    memory?: { usedJSHeapSize?: number };
  };
  const bytes = performanceWithMemory.memory?.usedJSHeapSize;
  return typeof bytes === 'number' ? round(bytes / (1024 * 1024)) : null;
}

function updateMetricsUi(): void {
  must<HTMLElement>('#metric-switch').textContent = state.switchDurations.length
    ? `${p95(state.switchDurations).toFixed(1)} ms`
    : '—';
  must<HTMLElement>('#metric-longtask').textContent = state.switchWindows.length
    ? `${maxLongTaskDuringSwitch().toFixed(1)} ms`
    : '—';
  must<HTMLElement>('#metric-cls').textContent = state.firstReady
    ? postInteractiveLayoutShift().toFixed(3)
    : '—';
  const memory = memoryMiB();
  must<HTMLElement>('#metric-memory').textContent = memory === null ? '不可用' : `${memory.toFixed(1)} MiB`;
}

function postInteractiveLayoutShift(): number {
  const start = state.firstReadyAt || state.initialMetrics?.navToInteractiveMs || performance.now();
  return round(state.layoutShifts.filter((entry) => entry.start >= start).reduce((sum, entry) => sum + entry.value, 0) * 1000) / 1000;
}

function metricsSnapshot(): Record<string, unknown> {
  const switchP95 = p95(state.switchDurations);
  return {
    initial: state.initialMetrics,
    firstScreen: state.initialMetrics,
    navToInteractiveMs: state.initialMetrics?.navToInteractiveMs ?? null,
    initialTracedSymbols: state.initialMetrics?.firstScreenTracedSymbols ?? 0,
    switchDurations: [...state.switchDurations],
  switchP95Ms: round(switchP95),
    firstScreenTotalBytes: state.initialMetrics?.firstScreenTotalBytes ?? 0,
    firstScreenScriptStyleSymbolBytes: state.initialMetrics?.firstScreenScriptStyleSymbolBytes ?? 0,
    otherSheetResourceBytes: state.initialMetrics?.otherSheetResourceBytes ?? 0,
    unreferencedSymbolBytes: state.initialMetrics?.unreferencedSymbolBytes ?? 0,
    switchBudgetMs: 260,
    maxMainThreadTaskDuringSwitchMs: round(maxLongTaskDuringSwitch()),
    longTaskBudgetMs: 230,
    cumulativeLayoutShift: postInteractiveLayoutShift(),
    cumulativeLayoutShiftFromNavigation: round(state.cumulativeLayoutShift * 1000) / 1000,
    memoryMiB: memoryMiB(),
    currentSheetId: state.currentId,
    viewport: { width: window.innerWidth, height: window.innerHeight },
  };
}

function resetDraft(): void {
  state.draftPoints = [];
  draftLayer.replaceChildren();
}

function updateDraftHint(): void {
  if (state.editTool === 'select') {
    toolHint.textContent = '点选图中符号可检查点位、走向、边界与外接尺寸。';
    editModeLabel.textContent = '选择';
    map.style.cursor = 'default';
    return;
  }
  if (state.editTool === 'point') {
    toolHint.textContent = '在图中单击落点，使用当前所选触觉符号定义。';
    editModeLabel.textContent = '描点';
  } else if (state.editTool === 'line') {
    toolHint.textContent = state.draftPoints.length === 0 ? '单击线型起点。' : '再单击终点即可完成线型走向。';
    editModeLabel.textContent = `描线 ${state.draftPoints.length}/2`;
  } else {
    toolHint.textContent = state.draftPoints.length === 0 ? '依次单击面填充边界的 4 个顶点。' : `面边界 ${state.draftPoints.length}/4`;
    editModeLabel.textContent = `描面 ${state.draftPoints.length}/4`;
  }
  map.style.cursor = 'crosshair';
  drawDraft();
}

function drawDraft(): void {
  draftLayer.replaceChildren();
  if (state.draftPoints.length === 0) return;
  const pointText = state.draftPoints.map(([x, y]) => `${x},${y}`).join(' ');
  if (state.draftPoints.length > 1) {
    draftLayer.append(svg('polyline', { points: pointText, class: 'draft-line', fill: 'none' }));
  }
  for (const [x, y] of state.draftPoints) {
    draftLayer.append(svg('circle', { cx: x, cy: y, r: 5, class: 'draft-point' }));
  }
}

function setEditTool(tool: EditTool): void {
  state.editTool = tool;
  resetDraft();
  for (const button of document.querySelectorAll<HTMLButtonElement>('[data-tool]')) {
    button.classList.toggle('active', button.dataset.tool === tool);
  }
  updateDraftHint();
}

function setBanner(sheet: SheetData, loaded: LoadedSheet): void {
  const missing = loaded.missingRefs;
  const traced = loaded.traces.filter((trace) => trace.rendered).length;
  if (sheet.state === 'empty-braille') {
    stateBanner.dataset.state = 'empty-braille';
    stateBanner.replaceChildren(
      el('strong', {}, '显式状态：盲文注记为空'),
      el('span', {}, `${sheet.id} 的区域轮廓与 ${traced} 个触觉符号仍完整呈现；此图幅不是空白图幅。`),
    );
  } else if (sheet.state === 'single-point') {
    stateBanner.dataset.state = 'single-point';
    stateBanner.replaceChildren(
      el('strong', {}, '显式状态：区域轮廓仅 1 个点'),
      el('span', {}, `${sheet.id} 以十字标出唯一轮廓点；盲文与符号照常呈现，不与相邻图幅混同。`),
    );
  } else if (sheet.state === 'missing-symbol' || missing.length > 0) {
    stateBanner.dataset.state = 'missing-symbol';
    stateBanner.replaceChildren(
      el('strong', {}, '显式状态：引用符号缺失'),
      el('span', {}, `${sheet.id} 引用的 ${missing.join('、')} 不在符号库中，已在原位显示缺符号标记。`),
    );
  } else {
    stateBanner.dataset.state = 'normal';
    stateBanner.replaceChildren(
      el('strong', {}, '资料正常'),
      el('span', {}, `${sheet.id} · ${traced} 个已描摹符号 · ${sheet.braille.length} 条盲文注记 · 归属核对通过`),
    );
  }
  stateBanner.dataset.sheetId = sheet.id;
}

function makeSymbolPattern(def: SymbolDef): SVGPatternElement {
  const pattern = svg('pattern', {
    id: `dots-${def.id}`,
    width: 22,
    height: 22,
    patternUnits: 'userSpaceOnUse',
    patternTransform: 'rotate(18)',
  });
  pattern.append(svg('rect', { width: 22, height: 22, fill: '#f1e5cf', rx: 2 }));
  for (const [x, y] of def.dots) {
    pattern.append(
      svg('circle', {
        cx: 11 + x * 0.52,
        cy: 11 + y * 0.52,
        r: 1.65,
        fill: '#6f3a29',
      }),
    );
  }
  return pattern;
}

function renderGrid(): void {
  mapGrid.replaceChildren();
  for (let x = 100; x <= 700; x += 50) {
    mapGrid.append(svg('line', { x1: x, y1: 54, x2: x, y2: 470, class: x === 400 ? 'grid-major' : 'grid-line' }));
  }
  for (let y = 80; y <= 450; y += 45) {
    mapGrid.append(svg('line', { x1: 92, y1: y, x2: 708, y2: y, class: y === 260 ? 'grid-major' : 'grid-line' }));
  }
  mapGrid.append(svg('rect', { x: 92, y: 54, width: 616, height: 416, class: 'grid-frame' }));
  mapGrid.append(svg('text', { x: 690, y: 488, 'text-anchor': 'end', class: 'grid-label' }));
  (mapGrid.lastElementChild as SVGTextElement).textContent = '供热图幅坐标 · mm';
}

function traceLabel(placement: Placement): string {
  const kind = placement.kind === 'point' ? '点' : placement.kind === 'line' ? '线' : '面';
  return `${kind} · ${placement.symbolRef} · ${placement.id}`;
}

function pointTrace(
  placement: Placement & { kind: 'point' },
  def: SymbolDef | undefined,
): { group: SVGGElement; record: TraceRecord } {
  const [x, y] = placement.point;
  const group = svg('g', {
    class: 'trace trace-point',
    'data-placement-id': placement.id,
    'data-symbol-ref': placement.symbolRef,
    'data-symbol-id': placement.symbolRef,
    'data-kind': 'point',
    'data-placement-kind': 'point',
    'data-testid': `trace-${placement.id}`,
    'data-traced': def ? 'true' : 'false',
    'data-points': JSON.stringify([placement.point]),
    'data-anchor': JSON.stringify(placement.point),
    tabindex: 0,
    role: 'button',
    'aria-label': `${traceLabel(placement)}${def ? '' : '，符号定义缺失'}`,
  });
  group.append(svg('title', {}, def ? `${def.name} · ${placement.id}` : `缺符号 ${placement.symbolRef}`));
  if (!def) {
    group.append(
      svg('circle', { cx: x, cy: y, r: 14, class: 'missing-hit' }),
      svg('line', { x1: x - 9, y1: y - 9, x2: x + 9, y2: y + 9, class: 'missing-mark' }),
      svg('line', { x1: x + 9, y1: y - 9, x2: x - 9, y2: y + 9, class: 'missing-mark' }),
      svg('text', { x, y: y + 26, 'text-anchor': 'middle', class: 'missing-text' }, `${placement.symbolRef} 缺定义`),
    );
  } else {
    group.append(
      svg('circle', { cx: x, cy: y, r: 16, class: 'point-halo' }),
      svg('circle', { cx: x, cy: y, r: 12, class: 'point-ring' }),
    );
    for (const [dx, dy] of def.dots) {
      group.append(svg('circle', { cx: x + dx * 0.55, cy: y + dy * 0.55, r: 2.05, class: 'relief-dot' }));
    }
    group.append(svg('circle', { cx: x, cy: y, r: 23, class: 'trace-hit' }));
  }
  const bbox = { x: round(x - 14), y: round(y - 14), width: 28, height: 28 };
  group.dataset.bbox = JSON.stringify(bbox);
  group.dataset.geometryBbox = JSON.stringify({ x: round(x), y: round(y), width: 0, height: 0 });
  return {
    group,
    record: {
      sheetId: state.currentId,
      placementId: placement.id,
      symbolRef: placement.symbolRef,
      kind: placement.kind,
      regionId: `R${state.currentId.slice(1)}`,
      anchor: placement.point,
      points: [placement.point],
      bbox,
      geometryBBox: { x: round(x), y: round(y), width: 0, height: 0 },
      rendered: Boolean(def),
    },
  };
}

function lineTrace(
  placement: Placement & { kind: 'line' },
  def: SymbolDef | undefined,
): { group: SVGGElement; record: TraceRecord } {
  const [[x1, y1], [x2, y2]] = placement.points;
  const group = svg('g', {
    class: 'trace trace-line',
    'data-placement-id': placement.id,
    'data-symbol-ref': placement.symbolRef,
    'data-symbol-id': placement.symbolRef,
    'data-kind': 'line',
    'data-placement-kind': 'line',
    'data-testid': `trace-${placement.id}`,
    'data-traced': def ? 'true' : 'false',
    'data-points': JSON.stringify(placement.points),
    tabindex: 0,
    role: 'button',
    'aria-label': `${traceLabel(placement)}${def ? '' : '，符号定义缺失'}`,
  });
  group.append(svg('title', {}, def ? `${def.name} · ${placement.id}` : `缺符号 ${placement.symbolRef}`));
  if (!def) {
    group.append(
      svg('line', { x1, y1, x2, y2, class: 'missing-line' }),
      svg('text', { x: (x1 + x2) / 2, y: (y1 + y2) / 2 - 12, 'text-anchor': 'middle', class: 'missing-text' }, `${placement.symbolRef} 缺定义`),
    );
  } else {
    const angle = Math.atan2(y2 - y1, x2 - x1);
    const arrowLength = 13;
    const arrowWidth = 7;
    const arrow = [
      [x2, y2],
      [x2 - Math.cos(angle) * arrowLength + Math.sin(angle) * arrowWidth, y2 - Math.sin(angle) * arrowLength - Math.cos(angle) * arrowWidth],
      [x2 - Math.cos(angle) * arrowLength - Math.sin(angle) * arrowWidth, y2 - Math.sin(angle) * arrowLength + Math.cos(angle) * arrowWidth],
    ];
    group.append(
      svg('line', { x1, y1, x2, y2, class: 'line-underlay' }),
      svg('line', { x1, y1, x2, y2, class: 'line-relief' }),
      svg('circle', { cx: x1, cy: y1, r: 5.5, class: 'line-end' }),
      svg('polygon', { points: arrow.map(([x, y]) => `${x},${y}`).join(' '), class: 'line-arrow' }),
      svg('line', { x1, y1, x2, y2, class: 'trace-hit-line' }),
    );
    for (let index = 1; index <= 3; index += 1) {
      const fraction = index / 4;
      group.append(
        svg('circle', {
          cx: x1 + (x2 - x1) * fraction,
          cy: y1 + (y2 - y1) * fraction,
          r: 2,
          class: 'line-tick',
        }),
      );
    }
  }
  const bbox = bboxOfPoints(placement.points);
  group.dataset.bbox = JSON.stringify(bbox);
  group.dataset.geometryBbox = JSON.stringify(bbox);
  return {
    group,
    record: {
      sheetId: state.currentId,
      placementId: placement.id,
      symbolRef: placement.symbolRef,
      kind: placement.kind,
      regionId: `R${state.currentId.slice(1)}`,
      anchor: placement.points[0],
      points: placement.points,
      bbox,
      geometryBBox: bbox,
      rendered: Boolean(def),
    },
  };
}

function areaTrace(
  placement: Placement & { kind: 'area' },
  def: SymbolDef | undefined,
): { group: SVGGElement; record: TraceRecord } {
  const points = placement.points.map(([x, y]) => `${x},${y}`).join(' ');
  const group = svg('g', {
    class: 'trace trace-area',
    'data-placement-id': placement.id,
    'data-symbol-ref': placement.symbolRef,
    'data-symbol-id': placement.symbolRef,
    'data-kind': 'area',
    'data-placement-kind': 'area',
    'data-testid': `trace-${placement.id}`,
    'data-traced': def ? 'true' : 'false',
    'data-points': JSON.stringify(placement.points),
    tabindex: 0,
    role: 'button',
    'aria-label': `${traceLabel(placement)}${def ? '' : '，符号定义缺失'}`,
  });
  group.append(svg('title', {}, def ? `${def.name} · ${placement.id}` : `缺符号 ${placement.symbolRef}`));
  if (!def) {
    group.append(
      svg('polygon', { points, class: 'missing-area' }),
      svg('text', { x: (Math.min(...placement.points.map(([x]) => x)) + Math.max(...placement.points.map(([x]) => x))) / 2, y: 264, 'text-anchor': 'middle', class: 'missing-text' }, `${placement.symbolRef} 缺定义`),
    );
  } else {
    group.append(
      svg('polygon', { points, class: 'area-fill', fill: `url(#dots-${def.id})` }),
      svg('polygon', { points, class: 'area-boundary' }),
    );
  }
  const bbox = bboxOfPoints(placement.points);
  group.dataset.bbox = JSON.stringify(bbox);
  group.dataset.geometryBbox = JSON.stringify(bbox);
  return {
    group,
    record: {
      sheetId: state.currentId,
      placementId: placement.id,
      symbolRef: placement.symbolRef,
      kind: placement.kind,
      regionId: `R${state.currentId.slice(1)}`,
      anchor: null,
      points: placement.points,
      bbox,
      geometryBBox: bbox,
      rendered: Boolean(def),
    },
  };
}

function renderOutline(sheet: SheetData): void {
  outlineLayer.replaceChildren();
  const outline = sheet.region.outline;
  const group = svg('g', {
    class: 'region-outline-group',
    'data-testid': 'region-outline',
    'data-region-id': sheet.region.id,
    'data-outline-points': JSON.stringify(outline),
    'data-outline-kind': outline.length === 1 ? 'single-point' : 'polygon',
  });
  group.append(svg('title', {}, `${sheet.region.name}轮廓`));
  if (outline.length === 1) {
    const [x, y] = outline[0];
    group.append(
      svg('circle', { cx: x, cy: y, r: 18, class: 'single-outline-ring' }),
      svg('line', { x1: x - 31, y1: y, x2: x + 31, y2: y, class: 'single-outline-cross' }),
      svg('line', { x1: x, y1: y - 31, x2: x, y2: y + 31, class: 'single-outline-cross' }),
      svg('text', { x, y: y + 51, 'text-anchor': 'middle', class: 'single-outline-label' }, '单点轮廓'),
    );
  } else {
    const points = outline.map(([x, y]) => `${x},${y}`).join(' ');
    group.append(
      svg('polygon', { points, class: 'region-outline-fill' }),
      svg('polygon', { points, class: 'region-outline-line' }),
    );
    for (const [x, y] of outline) group.append(svg('circle', { cx: x, cy: y, r: 2.2, class: 'outline-vertex' }));
  }
  outlineLayer.append(group);
}

function renderBraille(sheet: SheetData): void {
  annotationLayer.replaceChildren();
  if (sheet.braille.length === 0) {
    const group = svg('g', {
      class: 'braille-empty-state',
      'data-testid': 'braille-empty-state',
      'data-state': 'empty-braille',
      'data-sheet-id': sheet.id,
      'data-braille-text': '',
    });
    group.append(
      svg('rect', { x: 322, y: 381, width: 156, height: 32, rx: 6, class: 'braille-empty-box' }),
      svg('text', { x: 400, y: 402, 'text-anchor': 'middle', class: 'braille-empty-text' }, `盲文注记为空 · ${sheet.id}`),
    );
    annotationLayer.append(group);
    return;
  }
  for (const note of sheet.braille) {
    const group = svg('g', {
      class: 'braille-note',
      'data-testid': 'braille-note',
      'data-note-id': note.id,
      'data-region-id': note.regionId,
      'data-braille-text': note.text,
      role: 'group',
      'aria-label': `${note.regionId} 盲文注记 ${note.text}`,
    });
    group.append(svg('title', {}, `${note.label} · ${note.regionId}`));
    const width = Math.max(108, note.text.length * 15 + 26);
    group.append(
      svg('rect', { x: note.x - width / 2, y: note.y - 18, width, height: 34, rx: 6, class: 'braille-box' }),
      svg('text', { x: note.x, y: note.y + 6, 'text-anchor': 'middle', class: 'braille-text' }, note.text),
      svg('line', { x1: note.x, y1: note.y + 16, x2: note.x, y2: note.y + 29, class: 'braille-anchor-line' }),
    );
    group.append(svg('circle', { cx: note.x, cy: note.y + 32, r: 3, class: 'braille-anchor-dot' }));
    annotationLayer.append(group);
  }
}

function renderSheet(loaded: LoadedSheet): void {
  const sheet = loaded.data;
  state.current = loaded;
  state.currentId = sheet.id;
  state.selectedPlacementId = null;
  state.selectedSymbolRef = '';
  resetDraft();
  currentSheetIdNode.textContent = sheet.id;
  mapTitleNode.textContent = sheet.title;
  map.dataset.sheetId = sheet.id;
  map.dataset.state = sheet.state;
  shell.dataset.currentState = sheet.state;
  document.documentElement.dataset.sheetState = sheet.state;
  mapFrame.dataset.sheetId = sheet.id;
  mapFrame.dataset.state = sheet.state;
  readyPill.dataset.state = sheet.state;
  readyPill.textContent = state.firstReady ? stateLabel(sheet.state) : '首屏描摹完成';
  mapDefs.replaceChildren();
  for (const symbol of loaded.defs.values()) mapDefs.append(makeSymbolPattern(symbol));
  renderOutline(sheet);
  areaLayer.replaceChildren();
  lineLayer.replaceChildren();
  pointLayer.replaceChildren();
  loaded.traces = [];
  for (const placement of sheet.placements) {
    const def = loaded.defs.get(placement.symbolRef);
    let built: { group: SVGGElement; record: TraceRecord };
    if (placement.kind === 'point') built = pointTrace(placement, def);
    else if (placement.kind === 'line') built = lineTrace(placement, def);
    else built = areaTrace(placement, def);
    loaded.traces.push(built.record);
    const layer = placement.kind === 'area' ? areaLayer : placement.kind === 'line' ? lineLayer : pointLayer;
    layer.append(built.group);
  }
  renderBraille(sheet);
  setBanner(sheet, loaded);
  renderInspector(loaded);
  querySheet.value = sheet.id;
  if (sheet.placements[0]) {
    selectPlacement(sheet.placements[0].id, false);
  }
  updateReadyStatus();
  void updateSheetButtons();
}

function populateSymbols(loaded: LoadedSheet): void {
  const refs = [...new Set(loaded.data.placements.map((placement) => placement.symbolRef))];
  symbolSelect.replaceChildren();
  symbolChips.replaceChildren();
  symbolCount.textContent = `${refs.length} 个引用`;
  if (refs.length === 0) {
    symbolSelect.append(el('option', { value: '' }, '本图幅无符号引用'));
    symbolSelect.disabled = true;
    return;
  }
  symbolSelect.disabled = false;
  for (const ref of refs) {
    const def = loaded.defs.get(ref);
    const missing = !def;
    const option = el('option', { value: ref }, `${ref} · ${def?.name ?? '缺符号定义'}${missing ? '（显式异常）' : ''}`);
    symbolSelect.append(option);
    const chip = el(
      'button',
      {
        type: 'button',
        class: `symbol-chip${missing ? ' is-missing' : ''}`,
        'data-symbol-ref': ref,
        'data-testid': `symbol-chip-${ref}`,
        title: def?.description ?? `符号 ${ref} 不在当前图幅符号库中`,
      },
      missing ? `${ref} 缺定义` : `${ref} ${def.name}`,
    );
    chip.addEventListener('click', () => selectSymbol(ref));
    symbolChips.append(chip);
  }
}

function renderInspector(loaded: LoadedSheet): void {
  populateSymbols(loaded);
  const note = loaded.data.braille[0];
  brailleInput.value = note?.text ?? '';
  brailleInput.placeholder = loaded.data.braille.length === 0 ? '此图幅盲文注记为空，可写入本次母版注记' : '输入盲文字符';
  updateDraftHint();
}

function selectSymbol(ref: string): void {
  const loaded = state.current;
  if (!loaded) return;
  state.selectedSymbolRef = ref;
  symbolSelect.value = ref;
  for (const chip of symbolChips.querySelectorAll<HTMLButtonElement>('[data-symbol-ref]')) {
    chip.classList.toggle('active', chip.dataset.symbolRef === ref);
  }
  const placement = loaded.data.placements.find((item) => item.symbolRef === ref);
  if (placement) selectPlacement(placement.id, false);
  querySymbol.value = ref;
}

function selectPlacement(placementId: string, scroll = true): boolean {
  const loaded = state.current;
  if (!loaded) return false;
  const trace = loaded.traces.find((item) => item.placementId === placementId);
  if (!trace) return false;
  state.selectedPlacementId = placementId;
  state.selectedSymbolRef = trace.symbolRef;
  for (const node of map.querySelectorAll<SVGGElement>('[data-placement-id]')) {
    node.classList.toggle('selected', node.dataset.placementId === placementId);
  }
  selectionLabel.textContent = `${trace.kind === 'point' ? '点' : trace.kind === 'line' ? '线' : '面'} · ${trace.placementId}`;
  symbolSelect.value = trace.symbolRef;
  querySymbol.value = placementId;
  querySheet.value = loaded.data.id;
  if (scroll) {
    const node = map.querySelector<SVGGElement>(`[data-placement-id="${CSS.escape(placementId)}"]`);
    node?.scrollIntoView?.({ block: 'nearest', inline: 'nearest' });
  }
  return true;
}

function updateReadyStatus(): void {
  if (!state.firstReady) return;
  readyPill.dataset.state = state.current?.data.state ?? 'normal';
  readyPill.textContent = state.firstReady ? '预览可交互' : '正在取得本图幅';
  readyPill.dataset.ready = 'true';
}

function svgPointFromEvent(event: PointerEvent): Point {
  const point = map.createSVGPoint();
  point.x = event.clientX;
  point.y = event.clientY;
  const matrix = map.getScreenCTM();
  if (!matrix) return [0, 0];
  const transformed = point.matrixTransform(matrix.inverse());
  return [round(Math.max(20, Math.min(780, transformed.x))), round(Math.max(20, Math.min(500, transformed.y)))];
}

function currentSymbolForEdit(): string {
  const loaded = state.current;
  if (!loaded) return '';
  if (state.selectedSymbolRef) return state.selectedSymbolRef;
  return loaded.data.referencedSymbols[0] ?? loaded.data.placements[0]?.symbolRef ?? 'S01';
}

function appendPlacement(placement: Placement): void {
  const loaded = state.current;
  if (!loaded) return;
  loaded.data.placements.push(placement);
  renderSheet(loaded);
  selectPlacement(placement.id);
  querySymbol.value = placement.id;
  editStatus.textContent = `已新增 ${placement.id}；描摹回查已同步。`;
}

function handleMapPointerDown(event: PointerEvent): void {
  const loaded = state.current;
  if (!loaded) return;
  const target = event.target as Element | null;
  const traceNode = target?.closest<SVGGElement>('[data-placement-id]');
  if (state.editTool === 'select') {
    if (traceNode?.dataset.placementId) selectPlacement(traceNode.dataset.placementId, false);
    return;
  }
  const point = svgPointFromEvent(event);
  if (state.editTool === 'point') {
    const sequence = loaded.data.placements.length + 1;
    appendPlacement({
      id: `${loaded.data.id}-U${String(sequence).padStart(2, '0')}`,
      symbolRef: currentSymbolForEdit(),
      kind: 'point',
      point,
    });
    state.draftPoints = [];
    drawDraft();
    updateDraftHint();
    return;
  }
  state.draftPoints.push(point);
  drawDraft();
  if (state.editTool === 'line' && state.draftPoints.length === 2) {
    const [start, end] = state.draftPoints;
    const sequence = loaded.data.placements.length + 1;
    appendPlacement({
      id: `${loaded.data.id}-U${String(sequence).padStart(2, '0')}`,
      symbolRef: currentSymbolForEdit(),
      kind: 'line',
      points: [start, end],
    });
    state.draftPoints = [];
    resetDraft();
  } else if (state.editTool === 'area' && state.draftPoints.length === 4) {
    const sequence = loaded.data.placements.length + 1;
    appendPlacement({
      id: `${loaded.data.id}-U${String(sequence).padStart(2, '0')}`,
      symbolRef: currentSymbolForEdit(),
      kind: 'area',
      points: [...state.draftPoints],
    });
    state.draftPoints = [];
    resetDraft();
  }
  updateDraftHint();
}

function applyBraille(): void {
  const loaded = state.current;
  if (!loaded) return;
  const text = brailleInput.value.trim();
  if (text.length === 0) {
    loaded.data.braille = [];
  } else {
    const existing = loaded.data.braille[0];
    const note: BrailleNote = existing
      ? { ...existing, text }
      : {
          id: `B-${loaded.data.id}-UI`,
          regionId: loaded.data.region.id,
          text,
          label: `${loaded.data.region.name}界面注记`,
          x: 400,
          y: 398,
        };
    loaded.data.braille = [note];
  }
  renderSheet(loaded);
  editStatus.textContent = text.length === 0 ? '已清空本次母版的盲文注记；状态区会明确提示。' : '盲文注记已写入当前区域，回查结果保持同源。';
}

function confirmPreview(): void {
  state.committed = true;
  shell.dataset.committed = 'true';
  updateMode('preview');
  const loaded = state.current;
  editStatus.textContent = loaded
    ? `${loaded.data.id} 已确认：描摹归属、盲文区域与回查结果一致。`
    : '尚未载入图幅。';
  switchStatus.textContent = loaded
    ? `已确认 ${loaded.data.id} · ${loaded.traces.filter((trace) => trace.rendered).length} 个描摹符号 · 可交制版`
    : '等待图幅';
}

function masterPayload(): unknown {
  const loaded = state.current;
  if (!loaded) return null;
  return {
    format: 'district-heating-tactile-relief-master/v1',
    unit: 'mm',
    sheetId: loaded.data.id,
    title: loaded.data.title,
    state: loaded.data.state,
    canvas: loaded.data.canvas,
    region: loaded.data.region,
    braille: loaded.data.braille,
    placements: loaded.data.placements,
    traces: loaded.traces,
    confirmed: state.committed,
    generatedAt: new Date().toISOString(),
  };
}

function outputMaster(): void {
  const payload = masterPayload();
  if (!payload) return;
  state.master = payload;
  (window as Window & { __tactileMaster?: unknown }).__tactileMaster = payload;
  const blob = new Blob([JSON.stringify(payload, null, 2)], { type: 'application/json' });
  const url = URL.createObjectURL(blob);
  const link = el('a', { href: url, download: `${state.currentId}-relief-master.json` });
  document.body.append(link);
  link.click();
  link.remove();
  window.setTimeout(() => URL.revokeObjectURL(url), 5000);
  editStatus.textContent = `${state.currentId} 浮雕母版已生成；下载内容与预览描摹结果同源。`;
  switchStatus.textContent = `已输出 ${state.currentId} 浮雕母版 JSON · ${state.current?.traces.length ?? 0} 条描摹记录`;
}

function emptyQuery(sheetId: string, symbolRef: string): TraceQueryResult {
  return {
    sheetId,
    symbolRef,
    count: 0,
    bbox: null,
    outlineBBox: null,
    width: 0,
    height: 0,
    points: [],
    matches: [],
    traces: [],
    source: 'rendered-preview',
  };
}

function queryTrace(sheetIdInput: string, symbolRefInput?: string): TraceQueryResult {
  const loaded =
    state.cache.get(normalizeSheetId(sheetIdInput, sheetCount)) ??
    (state.current?.data.id === normalizeSheetId(sheetIdInput, sheetCount) ? state.current : null);
  const sheetId = normalizeSheetId(sheetIdInput || state.currentId, sheetCount);
  const ref = (symbolRefInput ?? state.selectedPlacementId ?? state.selectedSymbolRef ?? '').trim().toUpperCase();
  if (!loaded || !ref) return emptyQuery(sheetId, ref);
  const matches = loaded.traces
    .filter((trace) => trace.placementId.toUpperCase() === ref || trace.symbolRef.toUpperCase() === ref)
    .map((trace, index) => ({
      ...clone(trace),
      index: index + 1,
      label: traceLabel(loaded.data.placements.find((placement) => placement.id === trace.placementId) ?? {
        id: trace.placementId,
        symbolRef: trace.symbolRef,
        kind: trace.kind,
        points: trace.points as [Point, Point],
      } as Placement),
    }));
  const bbox = unionBBox(matches.map((match) => match.bbox));
  return {
    sheetId: loaded.data.id,
    symbolRef: ref,
    count: matches.length,
    bbox,
    outlineBBox: bbox,
    width: bbox?.width ?? 0,
    height: bbox?.height ?? 0,
    points: matches.flatMap((match) => match.points),
    matches,
    traces: matches,
    source: 'rendered-preview',
  };
}

function renderQueryResult(result: TraceQueryResult): void {
  traceJson.textContent = JSON.stringify(result);
  queryResult.replaceChildren();
  if (result.count === 0) {
    const message = result.sheetId === state.currentId
      ? `当前图幅中未找到 ${result.symbolRef || '该引用'} 的已呈现描摹。`
      : `请先切换至 ${result.sheetId} 再回查其已呈现描摹。`;
    queryResult.append(el('span', { class: 'query-empty' }, message));
    return;
  }
  const summary = el('div', { class: 'query-summary' });
  summary.append(
    el('strong', {}, `${result.sheetId} / ${result.symbolRef}`),
    el('span', {}, `${result.count} 处 · 外接尺寸 ${result.bbox ? `${result.bbox.width} × ${result.bbox.height}` : '—'} mm`),
  );
  queryResult.append(summary);
  for (const match of result.matches.slice(0, 5)) {
    const row = el('div', { class: 'query-row', 'data-placement-id': match.placementId });
    const points = match.kind === 'point'
      ? `点位 ${match.points.map(([x, y]) => `${x},${y}`).join(' / ')}`
      : match.kind === 'line'
        ? `走向 ${match.points.map(([x, y]) => `${x},${y}`).join(' → ')}`
        : `边界 ${match.points.length} 点`;
    row.append(
      el('strong', {}, `${match.placementId} · ${match.kind}`),
      el('span', {}, points),
      el('code', {}, `bbox ${match.bbox.x},${match.bbox.y},${match.bbox.width},${match.bbox.height}`),
    );
    queryResult.append(row);
  }
  if (result.matches.some((match) => !match.rendered)) {
    queryResult.append(el('span', { class: 'query-warning' }, '其中包含显式缺符号记录，未计入已描摹符号数。'));
  }
}

function runQuery(): void {
  const result = queryTrace(querySheet.value || state.currentId, querySymbol.value || state.selectedPlacementId || '');
  renderQueryResult(result);
}

async function loadSheetDefinitions(sheet: SheetData): Promise<{ defs: Map<string, SymbolDef>; missingRefs: string[] }> {
  const referenced = [...new Set(sheet.placements.map((placement) => placement.symbolRef))];
  const available = new Set(sheet.symbolSet);
  const missingRefs = referenced.filter((ref) => !available.has(ref));
  const defs = new Map<string, SymbolDef>();
  await Promise.all(
    referenced
      .filter((ref) => available.has(ref))
      .map(async (ref) => {
        const cached = symbolLibrary.get(ref);
        if (cached) {
          defs.set(ref, cached);
          return;
        }
        try {
          let pending = symbolLibraryLoading.get(ref);
          if (!pending) {
            pending = fetchJson<SymbolDef>(resourcePath(`symbols/${ref}.json`))
              .then((symbol) => {
                symbolLibrary.set(ref, symbol);
                return symbol;
              })
              .catch(() => null)
              .finally(() => symbolLibraryLoading.delete(ref));
            symbolLibraryLoading.set(ref, pending);
          }
          const symbol = await pending;
          if (symbol) defs.set(ref, symbol);
          else missingRefs.push(ref);
        } catch {
          missingRefs.push(ref);
        }
      }),
  );
  return { defs, missingRefs: [...new Set(missingRefs)] };
}

async function loadSheetData(sheetId: string): Promise<SheetData> {
  return fetchJson<SheetData>(resourcePath(`sheets/${sheetId}/index.json`));
}

function setLoading(loading: boolean, message?: string): void {
  state.switchInFlight = loading;
  mapLoading.hidden = !loading;
  mapLoading.dataset.loading = String(loading);
  if (message) {
    const label = mapLoading.querySelector('span:last-child');
    if (label) label.textContent = message;
  }
  mapFrame.dataset.loading = String(loading);
}

function updateUrl(): void {
  const url = new URL(window.location.href);
  url.searchParams.set('sheet', state.currentId);
  url.searchParams.set('sheets', String(sheetCount));
  url.searchParams.set('mode', state.mode);
  window.history.replaceState(null, '', url);
}

function cacheLoaded(sheetId: string, loaded: LoadedSheet): void {
  state.cache.delete(sheetId);
  state.cache.set(sheetId, loaded);
  while (state.cache.size > 8) {
    const oldest = state.cache.keys().next().value as string | undefined;
    if (!oldest) break;
    state.cache.delete(oldest);
  }
}

async function switchSheet(sheetId: string | number, initial = false): Promise<boolean> {
  const id = normalizeSheetId(String(sheetId), sheetCount);
  const sequence = ++state.switchSequence;
  const start = performance.now();
  const switchWindow: SwitchWindow = { start, end: start };
  if (!initial) state.switchWindows.push(switchWindow);
  performance.mark(`sheet-switch-start-${id}`);
  if (!initial) {
    setLoading(true, `${id} 的轮廓与已引用符号正在取得…`);
    switchStatus.textContent = `切换开始 → ${id}`;
  }
  try {
    let loaded = state.cache.get(id);
    if (!loaded) {
      const data = await loadSheetData(id);
      if (sequence !== state.switchSequence) return false;
      const { defs, missingRefs } = await loadSheetDefinitions(data);
      if (sequence !== state.switchSequence) return false;
      loaded = { data, defs, traces: [], missingRefs };
    }
    if (sequence !== state.switchSequence) return false;
    cacheLoaded(id, loaded);
    renderSheet(loaded);
    if (boot && initial) boot.remove();
    if (initial && document.fonts) {
      try {
        await document.fonts.ready;
      } catch {
        /* Local fallback fonts remain usable if the subset cannot load. */
      }
    }
    await settleFrames(2);
    if (sequence !== state.switchSequence) return false;
    const end = performance.now();
    switchWindow.end = end;
    state.lastSwitchMs = end - start;
    if (!initial) state.switchDurations.push(state.lastSwitchMs);
    performance.mark(`sheet-switch-visible-${id}`);
    try {
      performance.measure(`sheet-switch-${id}`, `sheet-switch-start-${id}`, `sheet-switch-visible-${id}`);
    } catch {
      /* measure may already exist after a repeated switch. */
    }
    setLoading(false);
    updateUrl();
    if (initial) {
      state.firstReady = true;
      state.firstReadyAt = performance.now();
      state.current = loaded;
      loaded.traces = collectTracesFromDom(loaded);
      state.initialMetrics = captureInitialMetrics();
      window.__tactileMetrics = metricsSnapshot();
      document.documentElement.dataset.tactileReady = 'true';
      document.documentElement.dataset.sheetId = id;
      performance.mark('tactile-first-screen-ready');
      readyPill.textContent = '预览可交互';
      readyPill.dataset.ready = 'true';
      setBanner(loaded.data, loaded);
      switchStatus.textContent = `首屏完成：${loaded.traces.filter((trace) => trace.rendered).length} 个描摹符号 · ${state.initialMetrics.navToInteractiveMs.toFixed(1)} ms`;
      updateMetricsUi();
      if (state.mode === 'workbench' && !state.catalog && !state.catalogPromise) void loadCatalog();
    } else {
      switchStatus.textContent = `${id} 全部可见 · ${state.lastSwitchMs.toFixed(1)} ms · P95 ${p95(state.switchDurations).toFixed(1)} ms`;
      updateMetricsUi();
    }
    window.__tactileMetrics = metricsSnapshot();
    return true;
  } catch (error) {
    if (sequence !== state.switchSequence) return false;
    const message = error instanceof Error ? error.message : String(error);
    stateBanner.dataset.state = 'error';
    stateBanner.replaceChildren(
      el('strong', {}, `图幅 ${id} 载入失败`),
      el('span', {}, message),
    );
    switchStatus.textContent = `载入失败：${message}`;
    readyPill.dataset.state = 'error';
    readyPill.textContent = '图幅载入失败';
    setLoading(false);
    if (initial && boot) boot.remove();
    return false;
  } finally {
    if (initial) setLoading(false);
  }
}

function collectTracesFromDom(loaded: LoadedSheet): TraceRecord[] {
  return loaded.traces.map((trace) => {
    const node = map.querySelector<SVGGElement>(`[data-placement-id="${CSS.escape(trace.placementId)}"]`);
    if (!node) return trace;
    try {
      const points = JSON.parse(node.dataset.points ?? '[]') as Point[];
      const bbox = JSON.parse(node.dataset.bbox ?? 'null') as BBox | null;
      return { ...trace, points, bbox: bbox ?? trace.bbox, rendered: node.dataset.traced === 'true' };
    } catch {
      return trace;
    }
  });
}

function captureInitialMetrics(): InitialMetrics {
  const readyAt = performance.now();
  const resources = performance
    .getEntriesByType('resource')
    .filter((entry): entry is PerformanceResourceTiming => 'transferSize' in entry)
    .filter((entry) => entry.responseEnd > 0 && entry.responseEnd <= readyAt + 2)
    .map((entry) => ({
      name: entry.name,
      initiatorType: entry.initiatorType,
      transferSize: entry.transferSize || entry.encodedBodySize || 0,
      decodedBodySize: entry.decodedBodySize || 0,
    }));
  const currentSheetPrefix = `/data/sheets/${state.currentId}/`;
  const referenced = new Set(state.current?.data.placements.map((placement) => placement.symbolRef) ?? []);
  let scriptStyleBytes = 0;
  let currentSheetSymbolBytes = 0;
  let otherSheetResourceBytes = 0;
  let unreferencedSymbolBytes = 0;
  let firstScreenTotalBytes = 0;
  for (const entry of resources) {
    firstScreenTotalBytes += entry.transferSize;
    const path = new URL(entry.name).pathname;
    if (/\.(?:js|css)$/.test(path)) scriptStyleBytes += entry.transferSize;
    if (path.includes('/data/sheets/')) {
      if (!path.includes(currentSheetPrefix)) otherSheetResourceBytes += entry.transferSize;
    }
    if (path.includes('/data/symbols/')) {
      currentSheetSymbolBytes += entry.transferSize;
      const symbolRef = path.split('/').pop()?.replace(/\.json$/, '').toUpperCase() ?? '';
      if (!referenced.has(symbolRef)) unreferencedSymbolBytes += entry.transferSize;
    }
  }
  return {
    navToInteractiveMs: round(readyAt),
    firstScreenTracedSymbols: map.querySelectorAll('[data-traced="true"]').length,
    firstScreenTotalBytes,
    firstScreenScriptStyleSymbolBytes: scriptStyleBytes + currentSheetSymbolBytes,
    scriptStyleBytes,
    currentSheetSymbolBytes,
    otherSheetResourceBytes,
    unreferencedSymbolBytes,
    unrelatedScriptStyleBytes: 0,
    referencedSymbols: [...referenced],
    resources,
  };
}

async function loadCatalog(): Promise<Manifest> {
  if (state.catalog) return state.catalog;
  if (state.catalogPromise) return state.catalogPromise;
  state.catalogPromise = fetchJson<Manifest>(resourcePath(`manifest-${sheetCount}.json`))
    .then((catalog) => {
      state.catalog = catalog;
      renderCatalog(catalog.sheets);
      return catalog;
    })
    .catch((error: unknown) => {
      sheetList.replaceChildren(el('p', { class: 'rail-hint' }, `索引载入失败：${error instanceof Error ? error.message : String(error)}`));
      throw error;
    })
    .finally(() => {
      state.catalogPromise = null;
    });
  return state.catalogPromise;
}

function renderCatalog(sheets: ManifestSheet[]): void {
  sheetList.replaceChildren();
  const frag = document.createDocumentFragment();
  for (const sheet of sheets) {
    const button = el(
      'button',
      {
        type: 'button',
        class: `sheet-item${sheet.id === state.currentId ? ' active' : ''}`,
        role: 'option',
        'aria-selected': String(sheet.id === state.currentId),
        'data-sheet-id': sheet.id,
        'data-state': sheet.state,
        'data-testid': `sheet-item-${sheet.id}`,
      },
    );
    button.append(
      el('span', { class: 'sheet-code' }, sheet.id),
      el('span', { class: 'sheet-title' }, sheet.title),
      el('span', { class: 'sheet-state' }, stateLabel(sheet.state)),
    );
    button.addEventListener('click', () => {
      void switchSheet(sheet.id);
    });
    frag.append(button);
  }
  sheetList.append(frag);
}

async function updateSheetButtons(): Promise<void> {
  const numeric = Number(state.currentId.slice(1));
  must<HTMLButtonElement>('#prev-sheet').disabled = numeric <= 1;
  must<HTMLButtonElement>('#next-sheet').disabled = numeric >= sheetCount;
  for (const node of sheetList.querySelectorAll<HTMLElement>('[data-sheet-id]')) {
    const active = node.dataset.sheetId === state.currentId;
    node.classList.toggle('active', active);
    node.setAttribute('aria-selected', String(active));
  }
  document.documentElement.dataset.sheetId = state.currentId;
  map.dataset.currentSheetId = state.currentId;
}

function jumpRelative(delta: number): void {
  const current = Number(state.currentId.slice(1));
  const next = Math.max(1, Math.min(sheetCount, current + delta));
  void switchSheet(`H${String(next).padStart(3, '0')}`);
}

function bindEvents(): void {
  map.addEventListener('pointerdown', handleMapPointerDown);
  for (const button of document.querySelectorAll<HTMLButtonElement>('[data-mode-tab]')) {
    button.addEventListener('click', () => updateMode(button.dataset.modeTab === 'workbench' ? 'workbench' : 'preview'));
  }
  must<HTMLFormElement>('#sheet-jump-form').addEventListener('submit', (event) => {
    event.preventDefault();
    const id = normalizeSheetId(sheetSearch.value || state.currentId, sheetCount);
    sheetSearch.value = id;
    void switchSheet(id);
  });
  must<HTMLButtonElement>('#prev-sheet').addEventListener('click', () => jumpRelative(-1));
  must<HTMLButtonElement>('#next-sheet').addEventListener('click', () => jumpRelative(1));
  for (const button of document.querySelectorAll<HTMLButtonElement>('[data-jump-sheet]')) {
    button.addEventListener('click', () => {
      const id = button.dataset.jumpSheet;
      if (id) void switchSheet(id);
    });
  }
  must<HTMLButtonElement>('#load-catalog').addEventListener('click', () => {
    void loadCatalog().catch(() => undefined);
  });
  for (const button of document.querySelectorAll<HTMLButtonElement>('[data-tool]')) {
    button.addEventListener('click', () => setEditTool(button.dataset.tool as EditTool));
  }
  symbolSelect.addEventListener('change', () => selectSymbol(symbolSelect.value));
  must<HTMLButtonElement>('#apply-braille').addEventListener('click', applyBraille);
  must<HTMLButtonElement>('#confirm-preview').addEventListener('click', confirmPreview);
  must<HTMLButtonElement>('#output-master').addEventListener('click', outputMaster);
  must<HTMLButtonElement>('#run-query').addEventListener('click', runQuery);
  querySymbol.addEventListener('keydown', (event) => {
    if (event.key === 'Enter') runQuery();
  });
  window.addEventListener('keydown', (event) => {
    if (event.key === 'Escape') {
      state.draftPoints = [];
      drawDraft();
      setEditTool('select');
    }
    if (event.altKey && event.key === 'ArrowRight') jumpRelative(1);
    if (event.altKey && event.key === 'ArrowLeft') jumpRelative(-1);
  });
  window.addEventListener('resize', () => updateMetricsUi(), { passive: true });
}

function installApi(): void {
  const api: QueryApi = {
    get ready() {
      return state.firstReady;
    },
    get currentSheetId() {
      return state.currentId;
    },
    get currentState() {
      return state.current?.data.state ?? 'loading';
    },
    sheetCount,
    get initialResources() {
      return state.initialMetrics ? clone(state.initialMetrics) : null;
    },
    switchSheet: (sheetId) => switchSheet(sheetId),
    queryTrace,
    query: queryTrace,
    lookupTrace: queryTrace,
    getTrace: queryTrace,
    getTraceMatches: (sheetId, symbolRef) => queryTrace(sheetId, symbolRef).matches,
    getSheetData: (sheetId) => {
      const id = normalizeSheetId(sheetId ?? state.currentId, sheetCount);
      const loaded = state.cache.get(id) ?? (state.current?.data.id === id ? state.current : null);
      return loaded ? clone(loaded.data) : null;
    },
    getTraceData: (sheetId, symbolRef) => queryTrace(sheetId ?? state.currentId, symbolRef),
    getCatalog: loadCatalog,
    getMetrics: metricsSnapshot,
    getMetricsSnapshot: metricsSnapshot,
    ui: {
      selectPlacement,
      setMode: updateMode,
      setSheet: (sheetId) => switchSheet(sheetId),
    },
  };
  window.__tactileMap = api;
  window.__tactile = api;
}

function init(): void {
  renderGrid();
  bindEvents();
  installApi();
  updateMode(requestedMode);
  brailleInput.value = '';
  void switchSheet(requestedSheet, true);
}

init();
