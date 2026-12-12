import type {
  FilterState,
  GraphCatalog,
  GraphCatalogEntry,
  GraphData,
  GraphEdge,
  GraphNode,
  HistoryAction,
  RenderGroup,
  RenderStats,
  WorkbenchMetrics,
  WorkbenchSession
} from './types';
import { GraphRenderer } from './graph-renderer';
import {
  clamp,
  communityColor,
  copyFilter,
  escapeHtml,
  formatNumber,
  formatCoordinate,
  percentile,
  roundStrength,
  typeColor
} from './utils';

type DrawerName = 'left' | 'right' | null;

type DragState = {
  pointerId: number;
  startX: number;
  startY: number;
  ids: string[];
  origins: Map<string, { x: number; y: number }>;
  moved: boolean;
  nodeChanged: boolean;
};

type PanState = {
  pointerId: number;
  x: number;
  y: number;
};

type PinchState = {
  pointerA: number;
  pointerB: number;
  startDistance: number;
  startScale: number;
  worldX: number;
  worldY: number;
};

type PointerRecord = { x: number; y: number; type: string };

const FALLBACK_CATALOG: GraphCatalog = {
  generatedAt: '2026-12-12',
  graphs: [
    {
      id: 'single-node',
      name: '单节点样本',
      description: '仅含一个节点且没有连线，画布仍应正常呈现。',
      nodeCount: 1,
      edgeCount: 0,
      communityCount: 1,
      eyebrow: '回退视图'
    }
  ]
};

export class GraphWorkbench {
  private readonly root: HTMLElement;
  private readonly editable: boolean;
  private readonly renderer: GraphRenderer;
  private readonly canvas: HTMLCanvasElement;
  private readonly host: HTMLElement;
  private catalog: GraphCatalog = FALLBACK_CATALOG;
  private session: WorkbenchSession | null = null;
  private currentEntry: GraphCatalogEntry | null = null;
  private readonly sessions = new Map<string, WorkbenchSession>();
  private readonly rawGraphCache = new Map<string, GraphData>();
  private readonly allTypes = new Set<string>();
  private drag: DragState | null = null;
  private pan: PanState | null = null;
  private pinch: PinchState | null = null;
  private readonly pointers = new Map<number, PointerRecord>();
  private hoveredGroupKey: string | null = null;
  private hoveredNodeIds: string[] = [];
  private pendingFilterBefore: FilterState | null = null;
  private latencyStartedAt: number | null = null;
  private interactionEndTimer = 0;
  private dragSettleTimer = 0;
  private dragSettleAt = 0;
  private lastInteractionSampleAt = 0;
  private loadingRequest = 0;
  private longTaskObserver: PerformanceObserver | null = null;
  private readonly metrics = {
    renders: 0,
    pendingFrames: 0,
    lastFrameMs: 0,
    frameIntervals: [] as number[],
    longTasks: [] as number[],
    dragLatencies: [] as number[],
    visibleNodes: 0,
    visibleEdges: 0
  };
  private toastTimer = 0;
  private initialReady = false;

  constructor(root: HTMLElement, editable: boolean) {
    this.root = root;
    this.editable = editable;
    root.innerHTML = this.template();
    document.body.classList.toggle('mode-view', !editable);
    document.body.dataset.mode = editable ? 'edit' : 'view';
    const canvas = this.query<HTMLCanvasElement>('#graph-canvas');
    const host = this.query<HTMLElement>('#graph-container');
    this.canvas = canvas;
    this.host = host;
    this.renderer = new GraphRenderer(host, canvas, (stats) => this.handleRender(stats));
    this.bindStaticEvents();
    this.observeLongTasks();
    performance.mark('graph-workbench-shell');
  }

  async boot(): Promise<void> {
    this.setLoading(true, '正在读取本地图谱目录');
    try {
      const response = await fetch(new URL(`./graphs/catalog.json`, document.baseURI), { cache: 'no-cache' });
      if (!response.ok) throw new Error(`catalog ${response.status}`);
      this.catalog = (await response.json()) as GraphCatalog;
    } catch {
      this.catalog = FALLBACK_CATALOG;
      this.showToast('图谱目录读取失败，已切换到本地回退样本', 'warning');
    }
    this.populateCatalog();
    const requested = this.readRequestedGraphId();
    const preferred = requested || this.catalog.graphs[0]?.id || 'single-node';
    await this.selectGraph(preferred, { fit: true, markReady: true });
  }

  private template(): string {
    const bodyMode = document.body.dataset.entry === 'view' || !this.editable;
    const editOnly = this.editable ? '' : ' hidden';
    return `
      <div class="app-shell">
        <header class="topbar">
          <div class="brand-block">
            <div class="brand-mark" aria-hidden="true">
              <svg viewBox="0 0 36 36" fill="none">
                <path d="M8 12.5 18 7l10 5.5M8 12.5v11L18 30l10-6.5v-11M8 12.5l10 6 10-6M18 18.5V30" stroke="currentColor" stroke-width="1.8"/>
                <circle cx="8" cy="12.5" r="3" fill="#f2c66d"/><circle cx="28" cy="12.5" r="3" fill="#f2c66d"/><circle cx="18" cy="18.5" r="3" fill="#f2c66d"/><circle cx="18" cy="30" r="3" fill="#f2c66d"/>
              </svg>
            </div>
            <div class="brand-copy">
              <div class="brand-title">织图 <span>ATLAS</span></div>
              <div class="brand-subtitle">社区图谱工作台</div>
            </div>
          </div>
          <nav class="view-switch" aria-label="视图入口">
            <a href="./index.html" class="view-tab ${bodyMode ? '' : 'is-active'}" data-testid="entry-edit" ${bodyMode ? '' : 'aria-current="page"'}>
              <svg viewBox="0 0 16 16" aria-hidden="true"><path d="m3 11 7.3-7.3 2 2L5 13H3v-2Z"/><path d="M9.6 4.5 11.5 6.4"/></svg>
              编辑视图
            </a>
            <a href="./view.html" class="view-tab ${bodyMode ? 'is-active' : ''}" data-testid="entry-view" ${bodyMode ? 'aria-current="page"' : ''}>
              <svg viewBox="0 0 16 16" aria-hidden="true"><path d="M1.8 8s2.2-3.7 6.2-3.7S14.2 8 14.2 8s-2.2 3.7-6.2 3.7S1.8 8 1.8 8Z"/><circle cx="8" cy="8" r="1.9"/></svg>
              只读浏览
            </a>
          </nav>
          <div class="top-status">
            <span class="live-dot" aria-hidden="true"></span>
            <span id="ready-status">本地图谱</span>
            <span class="status-rule" aria-hidden="true"></span>
            <span class="mode-label">${bodyMode ? '只读模式' : '编辑模式'}</span>
          </div>
        </header>

        <div class="workspace" id="workspace">
          <aside class="side-panel left-panel" id="left-panel" aria-label="图谱目录与筛选">
            <div class="panel-heading">
              <div>
                <span class="panel-kicker">LOCAL ATLAS</span>
                <h1>图谱目录</h1>
              </div>
              <button class="icon-button panel-close" type="button" data-close-drawer aria-label="关闭图谱目录">×</button>
            </div>
            <div class="panel-scroll">
              <section class="panel-section graph-picker-section">
                <label class="field-label" for="graph-select">当前图谱</label>
                <div class="select-wrap">
                  <select id="graph-select" data-testid="graph-select" aria-label="选择图谱"></select>
                  <svg viewBox="0 0 12 12" aria-hidden="true"><path d="m3 4.5 3 3 3-3"/></svg>
                </div>
                <p class="graph-description" id="graph-description"></p>
                <div class="summary-grid" id="graph-summary">
                  <div><strong>—</strong><span>节点</span></div>
                  <div><strong>—</strong><span>连线</span></div>
                  <div><strong>—</strong><span>社区</span></div>
                </div>
              </section>

              <section class="panel-section">
                <div class="section-title-row">
                  <div>
                    <span class="panel-kicker">SUBGRAPH</span>
                    <h2>子图筛选</h2>
                  </div>
                  <button class="text-button" id="reset-filter" type="button">重置</button>
                </div>
                <div class="field-group">
                  <div class="field-label-row"><span class="field-label">节点类型</span><span class="micro-count" id="type-count"></span></div>
                  <div class="type-filter-list" id="type-filters" data-testid="node-type-filter"></div>
                </div>
                <div class="field-group strength-group">
                  <div class="field-label-row">
                    <span class="field-label">连线强度</span>
                    <output id="strength-label" for="edge-min edge-max">0.00 – 1.00</output>
                  </div>
                  <div class="range-stack">
                    <div class="range-track" aria-hidden="true"><span id="range-fill"></span></div>
                    <input id="edge-min" data-testid="edge-min" class="range-input range-min" type="range" min="0" max="1" value="0" step="0.01" aria-label="最小连线强度" />
                    <input id="edge-max" data-testid="edge-max" class="range-input range-max" type="range" min="0" max="1" value="1" step="0.01" aria-label="最大连线强度" />
                  </div>
                  <div class="range-scale"><span>弱</span><span>等强度</span><span>强</span></div>
                </div>
              </section>

              <section class="panel-section community-section">
                <div class="section-title-row">
                  <div>
                    <span class="panel-kicker">COMMUNITIES</span>
                    <h2>社区归属</h2>
                  </div>
                  <span class="micro-count" id="community-count">—</span>
                </div>
                <div class="community-list" id="community-list" data-testid="community-list"></div>
              </section>
            </div>
            <div class="panel-foot">
              <span class="keycap">滚轮</span> 缩放
              <span class="keycap">拖拽</span> ${this.editable ? '节点 / 平移' : '平移'}
              <span class="keycap">0</span> 适配
            </div>
          </aside>

          <section class="stage" id="stage" aria-label="图谱画布区域">
            <div class="canvas-host" id="graph-container">
              <canvas id="graph-canvas" data-testid="graph-canvas" tabindex="0" aria-label="可交互图谱画布"></canvas>
              <div class="canvas-sheen" aria-hidden="true"></div>

              <div class="toolbar" id="toolbar">
                <div class="toolbar-copy">
                  <span class="toolbar-eyebrow" id="toolbar-eyebrow">LOCAL ATLAS</span>
                  <strong id="toolbar-title">正在载入图谱</strong>
                  <span id="toolbar-meta" class="toolbar-meta">准备画布</span>
                </div>
                <div class="toolbar-actions">
                  <button class="toolbar-button mobile-only" id="open-filters" type="button" aria-label="打开图谱与筛选">
                    <svg viewBox="0 0 18 18" aria-hidden="true"><path d="M2.5 4.5h13M5 9h8M7 13.5h4"/><circle cx="6" cy="4.5" r="1.4"/><circle cx="11" cy="9" r="1.4"/><circle cx="9" cy="13.5" r="1.4"/></svg>
                    <span>筛选</span>
                  </button>
                  <button class="toolbar-button mobile-only" id="open-inspector" type="button" aria-label="打开对象详情">
                    <svg viewBox="0 0 18 18" aria-hidden="true"><circle cx="9" cy="9" r="6.5"/><path d="M9 8v4M9 5.7v.2"/></svg>
                    <span>详情</span>
                  </button>
                  <span class="toolbar-divider mobile-only" aria-hidden="true"></span>
                  <button class="toolbar-button" id="fit-view" data-testid="fit-view" type="button" title="适配全部（0）" aria-label="适配全部图谱">
                    <svg viewBox="0 0 18 18" aria-hidden="true"><path d="M6.5 3H3v3.5M11.5 3H15v3.5M15 11.5V15h-3.5M6.5 15H3v-3.5"/></svg>
                  </button>
                  <button class="toolbar-button" id="zoom-out" data-testid="zoom-out" type="button" title="缩小" aria-label="缩小图谱">
                    <svg viewBox="0 0 18 18" aria-hidden="true"><circle cx="8.2" cy="8.2" r="5.4"/><path d="M12.2 12.2 15 15M5.7 8.2h5"/></svg>
                  </button>
                  <button class="toolbar-button" id="zoom-in" data-testid="zoom-in" type="button" title="放大" aria-label="放大图谱">
                    <svg viewBox="0 0 18 18" aria-hidden="true"><circle cx="8.2" cy="8.2" r="5.4"/><path d="M12.2 12.2 15 15M5.7 8.2h5M8.2 5.7v5"/></svg>
                  </button>
                  <span class="toolbar-divider"${editOnly} aria-hidden="true"></span>
                  <button class="toolbar-button" id="undo-button" data-testid="undo" type="button" title="撤销（Ctrl+Z）" aria-label="撤销上一步"${editOnly}>
                    <svg viewBox="0 0 18 18" aria-hidden="true"><path d="M6.5 5 3 8.5 6.5 12M3.4 8.5h6.4A4.6 4.6 0 0 1 14.4 13"/></svg>
                  </button>
                  <button class="toolbar-button" id="redo-button" data-testid="redo" type="button" title="重做（Ctrl+Shift+Z）" aria-label="重做下一步"${editOnly}>
                    <svg viewBox="0 0 18 18" aria-hidden="true"><path d="m11.5 5 3.5 3.5-3.5 3.5M14.6 8.5H8.2A4.6 4.6 0 0 0 3.6 13"/></svg>
                  </button>
                </div>
              </div>

              <div class="zoom-readout" id="zoom-readout" aria-live="polite">100%</div>

              <div class="canvas-hint" id="canvas-hint">
                <span class="hint-gesture" aria-hidden="true">
                  <svg viewBox="0 0 34 18"><path d="M6 9h16M17 4l5 5-5 5"/><circle cx="6" cy="9" r="3"/></svg>
                </span>
                <span>${this.editable ? '拖动节点调整社区边界 · 滚轮缩放核对局部' : '拖动平移 · 滚轮或双指缩放查看局部'}</span>
              </div>

              <div class="canvas-loading" id="load-state" role="status" aria-live="polite" hidden>
                <span class="spinner" aria-hidden="true"></span>
                <span id="load-message">正在载入图谱</span>
              </div>

              <div class="canvas-empty" id="canvas-empty" hidden>
                <div class="empty-orbit" aria-hidden="true"><span></span></div>
                <strong>当前筛选没有可呈现的内容</strong>
                <span>调整节点类型或连线强度区间后重试。</span>
              </div>

              <div class="hover-card" id="hover-card" role="tooltip" hidden></div>

              <div class="mobile-dock mobile-only">
                <button type="button" id="mobile-fit">适配</button>
                <button type="button" id="mobile-filters">图谱 · 筛选</button>
                <button type="button" id="mobile-details">对象详情</button>
              </div>
            </div>
          </section>

          <aside class="side-panel right-panel" id="right-panel" aria-label="对象详情">
            <div class="panel-heading inspector-heading">
              <div>
                <span class="panel-kicker">INSPECTOR</span>
                <h1>对象详情</h1>
              </div>
              <button class="icon-button panel-close" type="button" data-close-drawer aria-label="关闭对象详情">×</button>
            </div>
            <div class="panel-scroll inspector-scroll" id="inspector-content" data-testid="inspector"></div>
            <div class="inspector-footer">
              <span class="legend-line"><i class="legend-dot community-dot"></i> 社区色圈</span>
              <span class="legend-line"><i class="legend-dot strength-dot"></i> 连线强度</span>
            </div>
          </aside>

          <div class="drawer-scrim" id="drawer-scrim" hidden></div>
        </div>
        <div class="toast" id="toast" role="status" aria-live="polite"></div>
      </div>
    `;
  }

  private bindStaticEvents(): void {
    this.query<HTMLSelectElement>('#graph-select').addEventListener('change', (event) => {
      const target = event.currentTarget as HTMLSelectElement;
      void this.selectGraph(target.value, { fit: true });
    });
    this.query<HTMLButtonElement>('#fit-view').addEventListener('click', () => this.fitView());
    this.query<HTMLButtonElement>('#zoom-in').addEventListener('click', () => this.zoomBy(1.3));
    this.query<HTMLButtonElement>('#zoom-out').addEventListener('click', () => this.zoomBy(1 / 1.3));
    this.query<HTMLButtonElement>('#reset-filter').addEventListener('click', () => this.resetFilter());
    this.query<HTMLButtonElement>('#undo-button').addEventListener('click', () => this.undo());
    this.query<HTMLButtonElement>('#redo-button').addEventListener('click', () => this.redo());
    this.query<HTMLButtonElement>('#open-filters').addEventListener('click', () => this.setDrawer('left'));
    this.query<HTMLButtonElement>('#open-inspector').addEventListener('click', () => this.setDrawer('right'));
    this.query<HTMLButtonElement>('#mobile-filters').addEventListener('click', () => this.setDrawer('left'));
    this.query<HTMLButtonElement>('#mobile-details').addEventListener('click', () => this.setDrawer('right'));
    this.query<HTMLButtonElement>('#mobile-fit').addEventListener('click', () => this.fitView());
    this.query<HTMLElement>('#drawer-scrim').addEventListener('click', () => this.setDrawer(null));
    this.root.querySelectorAll<HTMLElement>('[data-close-drawer]').forEach((button) => {
      button.addEventListener('click', () => this.setDrawer(null));
    });

    this.bindStrengthInputs();
    this.bindCanvasEvents();
    this.bindKeyboard();
    window.addEventListener('resize', () => this.updateZoomReadout(), { passive: true });
  }

  private bindStrengthInputs(): void {
    const minInput = this.query<HTMLInputElement>('#edge-min');
    const maxInput = this.query<HTMLInputElement>('#edge-max');
    const prepare = () => {
      if (!this.session) return;
      this.pendingFilterBefore = copyFilter(this.session.filter);
    };
    const apply = (source: 'min' | 'max') => {
      if (!this.session) return;
      let min = roundStrength(Number(minInput.value));
      let max = roundStrength(Number(maxInput.value));
      if (min > max) {
        if (source === 'min') min = max;
        else max = min;
      }
      minInput.value = String(min);
      maxInput.value = String(max);
      this.session.filter.minStrength = min;
      this.session.filter.maxStrength = max;
      this.applyFilter();
      this.updateStrengthUI();
    };
    for (const input of [minInput, maxInput]) {
      input.addEventListener('pointerdown', prepare);
      input.addEventListener('focus', prepare);
      input.addEventListener('input', () => {
        if (this.session && !this.pendingFilterBefore) this.pendingFilterBefore = copyFilter(this.session.filter);
        this.beginInteraction();
        apply(input.id === 'edge-min' ? 'min' : 'max');
        this.renderer.keepAlive(260);
      });
      input.addEventListener('change', () => {
        if (!this.session) return;
        const before = this.pendingFilterBefore;
        this.pendingFilterBefore = null;
        if (!before) return;
        const after = copyFilter(this.session.filter);
        if (JSON.stringify(before) === JSON.stringify(after)) return;
        this.pushAction({ kind: 'filter', before, after });
      });
    }
  }

  private bindCanvasEvents(): void {
    this.canvas.addEventListener('pointerdown', (event) => this.onPointerDown(event));
    this.canvas.addEventListener('pointermove', (event) => this.onPointerMove(event));
    this.canvas.addEventListener('pointerup', (event) => this.onPointerUp(event));
    this.canvas.addEventListener('pointercancel', (event) => this.onPointerUp(event));
    this.canvas.addEventListener('pointerleave', () => {
      if (!this.drag && !this.pan && !this.pinch) this.clearHover();
    });
    this.canvas.addEventListener('wheel', (event) => this.onWheel(event), { passive: false });
    this.canvas.addEventListener('dblclick', (event) => this.onDoubleClick(event));
    this.canvas.addEventListener('contextmenu', (event) => event.preventDefault());
  }

  private bindKeyboard(): void {
    window.addEventListener('keydown', (event) => {
      const active = document.activeElement;
      const isTextEntry = active instanceof HTMLInputElement || active instanceof HTMLTextAreaElement || active instanceof HTMLSelectElement;
      const modifier = event.ctrlKey || event.metaKey;
      if (modifier && event.key.toLowerCase() === 'z') {
        event.preventDefault();
        if (event.shiftKey) this.redo();
        else this.undo();
        return;
      }
      if (modifier && event.key.toLowerCase() === 'y') {
        event.preventDefault();
        this.redo();
        return;
      }
      if (isTextEntry) return;
      if ((event.key === 'Delete' || event.key === 'Backspace') && this.editable) {
        if (this.session?.selectedEdgeId) {
          event.preventDefault();
          this.deleteEdge(this.session.selectedEdgeId);
        }
      } else if (event.key === 'Escape') {
        this.setDrawer(null);
        this.clearSelection();
      } else if (event.key === '0') {
        event.preventDefault();
        this.fitView();
      } else if (event.key === '+' || event.key === '=') {
        event.preventDefault();
        this.zoomBy(1.25);
      } else if (event.key === '-') {
        event.preventDefault();
        this.zoomBy(1 / 1.25);
      } else if (event.key === 'ArrowLeft' || event.key === 'ArrowRight' || event.key === 'ArrowUp' || event.key === 'ArrowDown') {
        if (document.activeElement === this.canvas) {
          event.preventDefault();
          const amount = event.shiftKey ? 120 : 48;
          this.renderer.panBy(
            event.key === 'ArrowLeft' ? amount : event.key === 'ArrowRight' ? -amount : 0,
            event.key === 'ArrowUp' ? amount : event.key === 'ArrowDown' ? -amount : 0
          );
          this.updateZoomReadout();
        }
      }
    });
  }

  private bindCommunityList(): void {
    this.query<HTMLElement>('#community-list').addEventListener('click', (event) => {
      const button = (event.target as HTMLElement).closest<HTMLButtonElement>('[data-community]');
      if (!button || !this.session) return;
      const community = button.dataset.community || '';
      void this.focusCommunity(community);
      if (window.matchMedia('(max-width: 860px)').matches) this.setDrawer(null);
    });
  }

  private bindInspectorEvents(): void {
    const inspector = this.query<HTMLElement>('#inspector-content');
    inspector.addEventListener('click', (event) => {
      const target = event.target as HTMLElement;
      const deleteEdgeButton = target.closest<HTMLButtonElement>('[data-delete-edge]');
      if (deleteEdgeButton && this.editable) {
        this.deleteEdge(deleteEdgeButton.dataset.deleteEdge || '');
        return;
      }
      const focusButton = target.closest<HTMLButtonElement>('[data-focus-community]');
      if (focusButton) {
        void this.focusCommunity(focusButton.dataset.focusCommunity || '');
        return;
      }
      const selectButton = target.closest<HTMLButtonElement>('[data-select-node]');
      if (selectButton && this.session) {
        const id = selectButton.dataset.selectNode || '';
        this.session.selectedNodeIds = [id];
        this.session.selectedEdgeId = null;
        this.renderer.setSelection(this.session.selectedNodeIds, null);
        this.renderInspector();
      }
    });
  }

  private onPointerDown(event: PointerEvent): void {
    if (!this.session) return;
    this.beginInteraction();
    const point = this.pointerPoint(event);
    this.pointers.set(event.pointerId, { ...point, type: event.pointerType });
    this.canvas.focus({ preventScroll: true });
    this.hideHoverCard();
    if (this.pointers.size === 2) {
      const ids = [...this.pointers.keys()];
      const first = this.pointers.get(ids[0]);
      const second = this.pointers.get(ids[1]);
      if (first && second) {
        this.drag = null;
        this.pan = null;
        const mid = { x: (first.x + second.x) / 2, y: (first.y + second.y) / 2 };
        const world = this.renderer.screenToWorld(mid.x, mid.y);
        const viewport = this.renderer.getViewport();
        this.pinch = {
          pointerA: ids[0],
          pointerB: ids[1],
          startDistance: Math.max(1, Math.hypot(first.x - second.x, first.y - second.y)),
          startScale: viewport.scale,
          worldX: world.x,
          worldY: world.y
        };
        this.canvas.setPointerCapture(event.pointerId);
        event.preventDefault();
        return;
      }
    }
    if (this.pinch) return;
    const group = this.renderer.hitTestNode(point.x, point.y);
    if (group) {
      this.selectGroup(group);
      if (this.editable && event.pointerType !== 'mouse' || this.editable) {
        this.renderer.setDragExclusion(group.ids);
        const origins = new Map<string, { x: number; y: number }>();
        for (const id of group.ids) {
          const node = this.renderer.getNode(id);
          if (node) origins.set(id, { x: node.x, y: node.y });
        }
        this.drag = {
          pointerId: event.pointerId,
          startX: point.x,
          startY: point.y,
          ids: group.ids.slice(),
          origins,
          moved: false,
          nodeChanged: false
        };
        this.canvas.setPointerCapture(event.pointerId);
      }
      return;
    }
    const edge = this.renderer.hitTestEdge(point.x, point.y);
    if (edge) {
      this.session.selectedNodeIds = [];
      this.session.selectedEdgeId = edge.id;
      this.renderer.setSelection([], edge.id);
      this.renderInspector();
      if (window.matchMedia('(max-width: 860px)').matches) this.setDrawer('right');
      return;
    }
    this.clearSelection(true);
    this.pan = { pointerId: event.pointerId, x: point.x, y: point.y };
    this.canvas.setPointerCapture(event.pointerId);
    this.canvas.classList.add('is-panning');
  }

  private onPointerMove(event: PointerEvent): void {
    if (!this.session) return;
    const point = this.pointerPoint(event);
    const record = this.pointers.get(event.pointerId);
    if (record) {
      record.x = point.x;
      record.y = point.y;
    }
    if (this.pinch) {
      const first = this.pointers.get(this.pinch.pointerA);
      const second = this.pointers.get(this.pinch.pointerB);
      if (first && second) {
        const distance = Math.max(1, Math.hypot(first.x - second.x, first.y - second.y));
        const mid = { x: (first.x + second.x) / 2, y: (first.y + second.y) / 2 };
        const scale = clamp(this.pinch.startScale * (distance / this.pinch.startDistance), 0.025, 18);
        this.renderer.setTransform(scale, mid.x - this.pinch.worldX * scale, mid.y - this.pinch.worldY * scale);
        this.updateZoomReadout();
      }
      event.preventDefault();
      return;
    }
    if (this.drag && this.drag.pointerId === event.pointerId) {
      this.beginInteraction(160);
      const dx = point.x - this.drag.startX;
      const dy = point.y - this.drag.startY;
      if (!this.drag.moved && Math.hypot(dx, dy) > 1.5) this.drag.moved = true;
      if (!this.drag.moved) return;
      const scale = this.renderer.getViewport().scale;
      for (const id of this.drag.ids) {
        const node = this.renderer.getNode(id);
        const origin = this.drag.origins.get(id);
        if (!node || !origin) continue;
        node.x = origin.x + dx / scale;
        node.y = origin.y + dy / scale;
        this.drag.nodeChanged = true;
      }
      this.renderer.refreshDraggedPositions();
      this.updateZoomReadout();
      this.canvas.classList.add('is-dragging');
      return;
    }
    if (this.pan && this.pan.pointerId === event.pointerId) {
      this.beginInteraction(160);
      this.renderer.panBy(point.x - this.pan.x, point.y - this.pan.y);
      this.pan.x = point.x;
      this.pan.y = point.y;
      this.updateZoomReadout();
      return;
    }
    if (event.pointerType === 'mouse') {
      this.updateHover(point.x, point.y);
    }
  }

  private onPointerUp(event: PointerEvent): void {
    this.pointers.delete(event.pointerId);
    if (this.pinch) {
      if (event.pointerId === this.pinch.pointerA || event.pointerId === this.pinch.pointerB) {
        this.pinch = null;
        this.canvas.classList.remove('is-panning');
      }
      return;
    }
    if (this.drag && this.drag.pointerId === event.pointerId) {
      const drag = this.drag;
      this.drag = null;
      this.canvas.classList.remove('is-dragging');
      this.renderer.pauseFrameSampling();
      window.clearTimeout(this.dragSettleTimer);
      this.dragSettleAt = performance.now() + 260;
      this.dragSettleTimer = window.setTimeout(() => {
        this.dragSettleAt = 0;
        this.renderer.endDragExclusion();
        this.renderer.commitEdgeCache();
      }, 260);
      if (drag.moved && drag.nodeChanged) {
        const moves: Array<{ id: string; fromX: number; fromY: number; toX: number; toY: number }> = [];
        for (const id of drag.ids) {
          const origin = drag.origins.get(id);
          const node = this.renderer.getNode(id);
          if (!origin || !node) continue;
          moves.push({ id, fromX: origin.x, fromY: origin.y, toX: node.x, toY: node.y });
        }
        this.pushAction({ kind: 'move', moves });
        this.latencyStartedAt = performance.now();
        this.renderer.schedule();
        if (window.matchMedia('(max-width: 860px)').matches) this.setDrawer('right');
      } else if (event.pointerType !== 'mouse' && window.matchMedia('(max-width: 860px)').matches) {
        this.setDrawer('right');
      }
      this.renderInspector();
      return;
    }
    if (this.pan && this.pan.pointerId === event.pointerId) {
      this.pan = null;
      this.canvas.classList.remove('is-panning');
      this.renderer.pauseFrameSampling();
    }
    this.renderer.keepAlive(180);
    this.bumpInteractionUntilIdle();
  }

  private onWheel(event: WheelEvent): void {
    if (!this.session) return;
    this.beginInteraction(520);
    event.preventDefault();
    const point = this.pointerPoint(event);
    const factor = Math.exp(-clamp(event.deltaY, -180, 180) * 0.0022);
    this.renderer.zoomAt(point.x, point.y, factor);
    this.hideHoverCard();
    this.updateZoomReadout();
    this.bumpInteractionUntilIdle();
  }

  private onDoubleClick(event: MouseEvent): void {
    if (!this.session) return;
    const point = this.pointerPoint(event);
    const group = this.renderer.hitTestNode(point.x, point.y);
    if (group) void this.focusCommunity(group.community);
  }

  private pointerPoint(event: MouseEvent | PointerEvent | WheelEvent): { x: number; y: number } {
    const rect = this.canvas.getBoundingClientRect();
    return { x: event.clientX - rect.left, y: event.clientY - rect.top };
  }

  private updateHover(x: number, y: number): void {
    const group = this.renderer.hitTestNode(x, y);
    if (!group) {
      this.clearHover();
      return;
    }
    if (group.key === this.hoveredGroupKey) return;
    this.hoveredGroupKey = group.key;
    this.hoveredNodeIds = group.ids.slice();
    this.renderer.setHover(this.hoveredNodeIds);
    const first = group.nodes[0];
    if (!first) return;
    const degree = this.session ? this.session.data.edges.filter((edge) => edge.source === first.id || edge.target === first.id).length : 0;
    const card = this.query<HTMLElement>('#hover-card');
    const stack = group.nodes.length > 1 ? `<span class="hover-stack">${group.nodes.length} 个节点在同一坐标</span>` : '';
    card.innerHTML = `
      <div class="hover-topline"><span class="type-pill">${escapeHtml(first.type)}</span>${stack}</div>
      <strong>${escapeHtml(first.name)}</strong>
      <div class="hover-community"><i style="background:${communityColor(first.community)}"></i>${escapeHtml(first.community)}${first.communityLabel ? ` · ${escapeHtml(first.communityLabel)}` : ''}</div>
      ${group.nodes.length > 1 ? `<p class="hover-note">该堆叠还包含：${group.nodes.slice(1, 4).map((node) => escapeHtml(node.name)).join('、')}${group.nodes.length > 4 ? '…' : ''}</p>` : ''}
      ${first.label ? `<p class="hover-label">${escapeHtml(first.label)}</p>` : ''}
      <div class="hover-foot"><span>强度均值 ${(degree ? this.session?.data.edges.filter((edge) => edge.source === first.id || edge.target === first.id).reduce((sum, edge) => sum + edge.strength, 0)! / degree : 0).toFixed(2)}</span><span>${degree} 条关联</span></div>
    `;
    card.hidden = false;
    const hostRect = this.host.getBoundingClientRect();
    const eventScreenX = this.canvas.getBoundingClientRect().left - hostRect.left + x;
    const eventScreenY = this.canvas.getBoundingClientRect().top - hostRect.top + y;
    const cardWidth = 286;
    const left = clamp(eventScreenX + 18, 10, hostRect.width - cardWidth - 10);
    const top = clamp(eventScreenY + 18, 64, hostRect.height - 190);
    card.style.transform = `translate3d(${left}px, ${top}px, 0)`;
  }

  private clearHover(): void {
    if (this.hoveredGroupKey === null) return;
    this.hoveredGroupKey = null;
    this.hoveredNodeIds = [];
    this.renderer.setHover([]);
    this.hideHoverCard();
  }

  private hideHoverCard(): void {
    const card = this.query<HTMLElement>('#hover-card');
    card.hidden = true;
  }

  private async selectGraph(id: string, options: { fit: boolean; markReady?: boolean } = { fit: true }): Promise<void> {
    const entry = this.catalog.graphs.find((graph) => graph.id === id) || this.catalog.graphs[0];
    if (!entry) return;
    const request = ++this.loadingRequest;
    this.setLoading(true, `正在载入「${entry.name}」`);
    this.setDrawer(null);
    let data = this.rawGraphCache.get(entry.id);
    if (!data) {
      try {
        const response = await fetch(new URL(`./graphs/${encodeURIComponent(entry.id)}.json`, document.baseURI), { cache: 'force-cache' });
        if (!response.ok) throw new Error(`graph ${entry.id} ${response.status}`);
        data = normalizeGraph(await response.json(), entry);
      } catch {
        this.showToast(`「${entry.name}」读取失败，已打开回退样本`, 'warning');
        data = createEmergencyGraph();
      }
      if (request !== this.loadingRequest) return;
      this.rawGraphCache.set(entry.id, data);
    }
    if (request !== this.loadingRequest) return;
    let session = this.sessions.get(entry.id);
    if (!session) {
      session = this.createSession(data);
      this.sessions.set(entry.id, session);
    }
    this.session = session;
    this.currentEntry = entry;
    this.allTypes.clear();
    for (const type of session.types) this.allTypes.add(type.type);
    this.query<HTMLSelectElement>('#graph-select').value = entry.id;
    try {
      localStorage.setItem('graph-workbench:last-graph', entry.id);
    } catch {
      // Local storage may be unavailable in kiosk/private contexts.
    }
    this.syncFilterControls();
    this.renderCatalogSummary();
    this.renderTypeFilters();
    this.renderCommunityList();
    const previousHover = this.hoveredNodeIds;
    this.hoveredNodeIds = [];
    this.renderer.setHover([]);
    this.hoveredGroupKey = null;
    if (previousHover.length) this.hideHoverCard();
    this.renderer.setFocus(session.focusedCommunity);
    this.applyFilter(false);
    if (options.fit) this.renderer.fitVisible();
    this.renderer.setSelection(session.selectedNodeIds, session.selectedEdgeId);
    this.renderInspector();
    this.updateHistoryButtons();
    this.renderer.renderNow();
    this.updateZoomReadout();
    this.setLoading(false);
    this.updateReady(!this.initialReady);
  }

  private createSession(data: GraphData): WorkbenchSession {
    const typeCounts = new Map<string, number>();
    const communities = new Map<string, { label: string; count: number }>();
    for (const node of data.nodes) {
      typeCounts.set(node.type, (typeCounts.get(node.type) || 0) + 1);
      const current = communities.get(node.community);
      if (current) current.count++;
      else communities.set(node.community, { label: node.communityLabel || '', count: 1 });
    }
    const types = [...typeCounts.entries()]
      .map(([type, count]) => ({ type, count }))
      .sort((a, b) => b.count - a.count || a.type.localeCompare(b.type, 'zh-CN'));
    return {
      data,
      filter: {
        types: types.map((entry) => entry.type),
        minStrength: 0,
        maxStrength: 1
      },
      types,
      communities: [...communities.entries()]
        .map(([idValue, entry]) => ({ id: idValue, label: entry.label, count: entry.count }))
        .sort((a, b) => b.count - a.count || a.id.localeCompare(b.id, 'zh-CN')),
      history: [],
      redo: [],
      selectedNodeIds: [],
      selectedEdgeId: null,
      focusedCommunity: null
    };
  }

  private populateCatalog(): void {
    const select = this.query<HTMLSelectElement>('#graph-select');
    select.innerHTML = this.catalog.graphs
      .map(
        (graph) =>
          `<option value="${escapeHtml(graph.id)}">${escapeHtml(graph.name)} · ${formatNumber(graph.nodeCount)} 节点</option>`
      )
      .join('');
    this.bindCommunityList();
    this.bindInspectorEvents();
  }

  private readRequestedGraphId(): string | null {
    const params = new URLSearchParams(window.location.search);
    const query = params.get('graph');
    if (query) return query;
    const hash = window.location.hash.replace(/^#\/?/, '');
    if (hash && this.catalog.graphs.some((graph) => graph.id === hash)) return hash;
    try {
      return localStorage.getItem('graph-workbench:last-graph');
    } catch {
      return null;
    }
  }

  private renderCatalogSummary(): void {
    if (!this.session || !this.currentEntry) return;
    const entry = this.currentEntry;
    const description = this.query<HTMLElement>('#graph-description');
    description.textContent = entry.description || this.session.data.description || '';
    const summary = this.query<HTMLElement>('#graph-summary');
    summary.innerHTML = `
      <div><strong>${formatNumber(this.session.data.nodes.length)}</strong><span>节点</span></div>
      <div><strong>${formatNumber(this.session.data.edges.length)}</strong><span>连线</span></div>
      <div><strong>${formatNumber(this.session.communities.length)}</strong><span>社区</span></div>
    `;
    this.query<HTMLElement>('#toolbar-eyebrow').textContent = `${entry.eyebrow || 'LOCAL ATLAS'} / ${entry.id.toUpperCase()}`;
    this.query<HTMLElement>('#toolbar-title').textContent = this.session.data.name;
    this.query<HTMLElement>('#community-count').textContent = `${this.session.communities.length} 组`;
    this.updateVisibleSummary();
  }

  private renderTypeFilters(): void {
    if (!this.session) return;
    const container = this.query<HTMLElement>('#type-filters');
    container.innerHTML = this.session.types
      .map((entry) => {
        const checked = this.session?.filter.types.includes(entry.type) ? 'checked' : '';
        return `
          <label class="type-chip">
            <input type="checkbox" value="${escapeHtml(entry.type)}" ${checked} />
            <span class="type-swatch" style="background:${typeColor(entry.type, [...this.allTypes])}"></span>
            <span class="type-name">${escapeHtml(entry.type)}</span>
            <span class="type-count">${formatNumber(entry.count)}</span>
          </label>
        `;
      })
      .join('');
    container.querySelectorAll<HTMLInputElement>('input[type="checkbox"]').forEach((input) => {
      input.addEventListener('change', () => this.onTypeFilterChange(input));
    });
    this.query<HTMLElement>('#type-count').textContent = `${this.session.filter.types.length}/${this.session.types.length}`;
  }

  private onTypeFilterChange(input: HTMLInputElement): void {
    if (!this.session) return;
    this.beginInteraction();
    const before = copyFilter(this.session.filter);
    const type = input.value;
    if (input.checked && !this.session.filter.types.includes(type)) this.session.filter.types.push(type);
    if (!input.checked) this.session.filter.types = this.session.filter.types.filter((item) => item !== type);
    this.query<HTMLElement>('#type-count').textContent = `${this.session.filter.types.length}/${this.session.types.length}`;
    this.applyFilter();
    this.pushAction({ kind: 'filter', before, after: copyFilter(this.session.filter) });
  }

  private syncFilterControls(): void {
    if (!this.session) return;
    this.renderTypeFilters();
    const minInput = this.query<HTMLInputElement>('#edge-min');
    const maxInput = this.query<HTMLInputElement>('#edge-max');
    minInput.value = String(this.session.filter.minStrength);
    maxInput.value = String(this.session.filter.maxStrength);
    this.updateStrengthUI();
  }

  private updateStrengthUI(): void {
    if (!this.session) return;
    const min = this.session.filter.minStrength;
    const max = this.session.filter.maxStrength;
    this.query<HTMLOutputElement>('#strength-label').textContent = `${min.toFixed(2)} – ${max.toFixed(2)}`;
    const fill = this.query<HTMLElement>('#range-fill');
    fill.style.left = `${min * 100}%`;
    fill.style.width = `${Math.max(0, max - min) * 100}%`;
    const minInput = this.query<HTMLInputElement>('#edge-min');
    const maxInput = this.query<HTMLInputElement>('#edge-max');
    minInput.value = String(min);
    maxInput.value = String(max);
  }

  private renderCommunityList(): void {
    if (!this.session) return;
    const total = this.session.data.nodes.length || 1;
    const container = this.query<HTMLElement>('#community-list');
    container.innerHTML = this.session.communities
      .map((community) => {
        const active = this.session?.focusedCommunity === community.id;
        const percentage = (community.count / total) * 100;
        return `
          <button type="button" class="community-row ${active ? 'is-active' : ''}" data-community="${escapeHtml(community.id)}" aria-label="展开${escapeHtml(community.id)}社区">
            <span class="community-swatch" style="background:${communityColor(community.id)}"></span>
            <span class="community-copy">
              <span class="community-name">${escapeHtml(community.id)}${community.label ? `<small>${escapeHtml(community.label)}</small>` : ''}</span>
              <span class="community-bar"><i style="width:${percentage.toFixed(1)}%;background:${communityColor(community.id)}"></i></span>
            </span>
            <span class="community-size">${formatNumber(community.count)}</span>
            <span class="community-chevron">${active ? '收起' : '展开'}</span>
          </button>
        `;
      })
      .join('');
  }

  private async focusCommunity(community: string): Promise<void> {
    if (!this.session) return;
    this.beginInteraction();
    const current = this.session.focusedCommunity;
    const next = current === community ? null : community;
    this.session.focusedCommunity = next;
    this.renderer.setFocus(next);
    if (next) {
      this.renderer.fitCommunity(next, 92);
      this.showToast(`已展开 ${next}，视图聚焦到社区边界`, 'info');
    } else {
      this.renderer.fitVisible();
      this.showToast('已收起社区聚焦，回到全图', 'info');
    }
    this.renderer.keepAlive(320);
    this.renderCommunityList();
    this.updateZoomReadout();
    if (window.matchMedia('(max-width: 860px)').matches) this.setDrawer(null);
  }

  private applyFilter(fit = false): void {
    if (!this.session) return;
    const typeSet = new Set(this.session.filter.types);
    const visibleNodes = this.session.data.nodes.filter((node) => typeSet.has(node.type));
    const visibleIds = new Set(visibleNodes.map((node) => node.id));
    const visibleEdges = this.session.data.edges.filter(
      (edge) =>
        visibleIds.has(edge.source) &&
        visibleIds.has(edge.target) &&
        edge.strength >= this.session!.filter.minStrength - 0.0001 &&
        edge.strength <= this.session!.filter.maxStrength + 0.0001
    );
    if (this.session.selectedEdgeId && !visibleEdges.some((edge) => edge.id === this.session?.selectedEdgeId)) {
      this.session.selectedEdgeId = null;
    }
    this.session.selectedNodeIds = this.session.selectedNodeIds.filter((id) => visibleIds.has(id));
    this.renderer.setVisible(visibleNodes, visibleEdges, fit);
    this.renderer.setSelection(this.session.selectedNodeIds, this.session.selectedEdgeId);
    this.updateVisibleSummary();
    this.updateEmptyState(visibleNodes.length);
    this.renderInspector();
  }

  private updateVisibleSummary(): void {
    if (!this.session) return;
    const visibleNodes = this.renderer.getVisibleNodes().length;
    const visibleEdges = this.renderer.getVisibleEdges().length;
    const meta = this.query<HTMLElement>('#toolbar-meta');
    meta.innerHTML = `<span>${formatNumber(this.session.data.nodes.length)} 节点</span><span>${formatNumber(this.session.data.edges.length)} 连线</span><span class="filtered-count">可见 ${formatNumber(visibleNodes)} / ${formatNumber(visibleEdges)}</span>`;
    const canvas = this.canvas;
    canvas.dataset.nodeCount = String(this.session.data.nodes.length);
    canvas.dataset.edgeCount = String(this.session.data.edges.length);
    canvas.dataset.visibleNodeCount = String(visibleNodes);
    canvas.dataset.visibleEdgeCount = String(visibleEdges);
    canvas.dataset.communityCount = String(this.session.communities.length);
  }

  private resetFilter(): void {
    if (!this.session) return;
    const before = copyFilter(this.session.filter);
    this.session.filter = {
      types: this.session.types.map((entry) => entry.type),
      minStrength: 0,
      maxStrength: 1
    };
    this.syncFilterControls();
    this.applyFilter();
    this.pushAction({ kind: 'filter', before, after: copyFilter(this.session.filter) });
  }

  private resetFilterFromHistory(filter: FilterState): void {
    if (!this.session) return;
    this.session.filter = copyFilter(filter);
    this.syncFilterControls();
    this.applyFilter();
  }

  private updateEmptyState(visibleNodes: number): void {
    const empty = this.query<HTMLElement>('#canvas-empty');
    empty.hidden = visibleNodes > 0;
  }


  private pushAction(action: HistoryAction): void {
    if (!this.session) return;
    this.session.history.push(action);
    this.session.redo = [];
    this.updateHistoryButtons();
  }

  private undo(): void {
    if (!this.editable || !this.session) return;
    const action = this.session.history.pop();
    if (!action) {
      this.showToast('没有可撤销的改动', 'info');
      return;
    }
    this.applyHistoryAction(action, true);
    this.session.redo.push(action);
    this.updateHistoryButtons();
  }

  private redo(): void {
    if (!this.editable || !this.session) return;
    const action = this.session.redo.pop();
    if (!action) {
      this.showToast('没有可重做的改动', 'info');
      return;
    }
    this.applyHistoryAction(action, false);
    this.session.history.push(action);
    this.updateHistoryButtons();
  }

  private applyHistoryAction(action: HistoryAction, reverse: boolean): void {
    if (!this.session) return;
    if (action.kind === 'move') {
      for (const move of action.moves) {
        const node = this.session.data.nodes.find((candidate) => candidate.id === move.id);
        if (!node) continue;
        node.x = reverse ? move.fromX : move.toX;
        node.y = reverse ? move.fromY : move.toY;
      }
      this.renderer.refreshPositions();
      this.latencyStartedAt = performance.now();
      this.renderInspector();
    } else if (action.kind === 'delete-edge') {
      if (reverse) {
        if (!this.session.data.edges.some((edge) => edge.id === action.edge.id)) {
          this.session.data.edges.splice(Math.min(action.index, this.session.data.edges.length), 0, action.edge);
        }
      } else {
        const index = this.session.data.edges.findIndex((edge) => edge.id === action.edge.id);
        if (index >= 0) this.session.data.edges.splice(index, 1);
        if (this.session.selectedEdgeId === action.edge.id) this.session.selectedEdgeId = null;
      }
      this.applyFilter();
    } else {
      this.resetFilterFromHistory(reverse ? action.before : action.after);
    }
  }

  private updateHistoryButtons(): void {
    const undo = this.query<HTMLButtonElement>('#undo-button');
    const redo = this.query<HTMLButtonElement>('#redo-button');
    undo.disabled = !this.session || this.session.history.length === 0;
    redo.disabled = !this.session || this.session.redo.length === 0;
    undo.classList.toggle('has-history', Boolean(this.session?.history.length));
    redo.classList.toggle('has-history', Boolean(this.session?.redo.length));
  }

  private deleteEdge(edgeId: string): void {
    if (!this.editable || !this.session || !edgeId) return;
    const index = this.session.data.edges.findIndex((edge) => edge.id === edgeId);
    if (index < 0) return;
    const edge = this.session.data.edges[index];
    this.session.data.edges.splice(index, 1);
    if (this.session.selectedEdgeId === edgeId) this.session.selectedEdgeId = null;
    this.pushAction({ kind: 'delete-edge', edge, index });
    this.applyFilter();
    this.showToast('连线已删除，可按 Ctrl+Z 撤销', 'success');
  }

  private selectGroup(group: RenderGroup): void {
    if (!this.session) return;
    this.session.selectedNodeIds = group.ids.slice();
    this.session.selectedEdgeId = null;
    this.renderer.setSelection(this.session.selectedNodeIds, null);
    this.renderInspector();
  }

  private clearSelection(render = true): void {
    if (!this.session) return;
    this.session.selectedNodeIds = [];
    this.session.selectedEdgeId = null;
    if (render) this.renderer.setSelection([], null);
    this.renderInspector();
  }

  private renderInspector(): void {
    if (!this.session) return;
    const container = this.query<HTMLElement>('#inspector-content');
    if (this.session.selectedEdgeId) {
      const edge = this.session.data.edges.find((candidate) => candidate.id === this.session?.selectedEdgeId);
      if (edge) {
        const source = this.session.data.nodes.find((node) => node.id === edge.source);
        const target = this.session.data.nodes.find((node) => node.id === edge.target);
        container.innerHTML = `
          <div class="inspector-empty-head"><span class="selection-kicker">SELECTED EDGE</span><span class="selection-type">连线</span></div>
          <h2 class="inspector-title">${escapeHtml(source ? source.name : edge.source)} <span class="arrow">↔</span> ${escapeHtml(target ? target.name : edge.target)}</h2>
          <div class="inspector-badges"><span class="strength-badge">强度 ${edge.strength.toFixed(2)}</span>${source && target && source.community !== target.community ? '<span class="cross-badge">跨社区</span>' : '<span class="local-badge">社区内</span>'}</div>
          <div class="detail-grid">
            <div><span>来源</span><strong>${escapeHtml(source?.community || '未知')}</strong></div>
            <div><span>目标</span><strong>${escapeHtml(target?.community || '未知')}</strong></div>
            <div><span>来源类型</span><strong>${escapeHtml(source?.type || '—')}</strong></div>
            <div><span>目标类型</span><strong>${escapeHtml(target?.type || '—')}</strong></div>
          </div>
          ${this.editable ? `<button class="danger-button" type="button" data-delete-edge="${escapeHtml(edge.id)}" data-testid="delete-edge">删除这条连线</button><p class="keyboard-note">也可选中后按 Delete 键</p>` : '<div class="readonly-note">只读视图不允许修改图谱</div>'}
        `;
        return;
      }
    }
    if (this.session.selectedNodeIds.length > 0) {
      const nodes = this.session.selectedNodeIds
        .map((id) => this.session?.data.nodes.find((node) => node.id === id))
        .filter((node): node is GraphNode => Boolean(node));
      if (nodes.length === 0) {
        container.innerHTML = this.emptyInspector();
        return;
      }
      const first = nodes[0];
      const degree = this.session.data.edges.filter((edge) => edge.source === first.id || edge.target === first.id);
      const communityNodes = this.session.data.nodes.filter((node) => node.community === first.community);
      const selectedEdgeRows = degree.slice(0, 8).map((edge) => {
        const otherId = edge.source === first.id ? edge.target : edge.source;
        const other = this.session?.data.nodes.find((node) => node.id === otherId);
        return `
          <div class="incident-row">
            <span class="incident-strength" style="--strength:${edge.strength}"></span>
            <span class="incident-name">${escapeHtml(other?.name || otherId)}</span>
            <span class="incident-value">${edge.strength.toFixed(2)}</span>
            ${this.editable ? `<button type="button" class="incident-delete" title="删除连线" aria-label="删除与${escapeHtml(other?.name || otherId)}的连线" data-delete-edge="${escapeHtml(edge.id)}">×</button>` : ''}
          </div>
        `;
      }).join('');
      const nodeCards = nodes.length > 1
        ? `<div class="stack-list">${nodes.map((node) => `<button type="button" class="stack-node" data-select-node="${escapeHtml(node.id)}"><span>${escapeHtml(node.name)}</span><small>${escapeHtml(node.type)}</small></button>`).join('')}</div>`
        : '';
      container.innerHTML = `
        <div class="inspector-empty-head"><span class="selection-kicker">SELECTED NODE${nodes.length > 1 ? ' STACK' : ''}</span><span class="selection-type" style="--node-color:${communityColor(first.community)}">${escapeHtml(first.type)}</span></div>
        <h2 class="inspector-title full-text">${escapeHtml(first.name)}</h2>
        <div class="inspector-badges"><span class="community-badge"><i style="background:${communityColor(first.community)}"></i>${escapeHtml(first.community)}</span>${first.communityLabel ? `<span class="soft-badge">${escapeHtml(first.communityLabel)}</span>` : ''}${nodes.length > 1 ? `<span class="stack-badge">${nodes.length} 个重合</span>` : ''}</div>
        ${first.label ? `<div class="long-label"><span>备注</span><p>${escapeHtml(first.label)}</p></div>` : ''}
        <div class="detail-grid">
          <div><span>坐标 X</span><strong>${formatCoordinate(first.x)}</strong></div>
          <div><span>坐标 Y</span><strong>${formatCoordinate(first.y)}</strong></div>
          <div><span>社区节点</span><strong>${formatNumber(communityNodes.length)}</strong></div>
          <div><span>关联连线</span><strong>${formatNumber(degree.length)}</strong></div>
        </div>
        <div class="inspector-actions">
          <button class="secondary-button" type="button" data-focus-community="${escapeHtml(first.community)}">展开所在社区</button>
          <span class="coordinate-note">Node ID · ${escapeHtml(first.id)}</span>
        </div>
        ${nodeCards}
        <div class="incident-section">
          <div class="subsection-head"><span>关联连线</span><span>${degree.length} 条${degree.length > 8 ? ' · 显示前 8 条' : ''}</span></div>
          <div class="incident-list">${selectedEdgeRows || '<p class="empty-copy">该节点没有关联连线</p>'}</div>
        </div>
        ${this.editable ? '<p class="keyboard-note">拖动节点可调整边界；选中连线后按 Delete 可删除。</p>' : '<div class="readonly-note">只读视图保留完整标签与关联详情</div>'}
      `;
      return;
    }
    container.innerHTML = this.emptyInspector();
  }

  private emptyInspector(): string {
    return `
      <div class="empty-inspector-art" aria-hidden="true">
        <span class="orbit orbit-a"></span><span class="orbit orbit-b"></span><span class="orbit orbit-c"></span>
      </div>
      <div class="inspector-placeholder">
        <span class="panel-kicker">NOTHING SELECTED</span>
        <h2>选中节点或连线</h2>
        <p>悬停可查看完整名称与长标签；点击后在画布上拖动节点，或删除选中的连线。</p>
      </div>
      <div class="inspector-guide">
        <div><span class="guide-index">01</span><div><strong>先看社区</strong><p>每个社区有统一色圈与轮廓，双击节点可展开所在社区。</p></div></div>
        <div><span class="guide-index">02</span><div><strong>再消歧义</strong><p>同一坐标的节点以堆叠环呈现，点击后可逐一核对。</p></div></div>
        <div><span class="guide-index">03</span><div><strong>最后确认</strong><p>筛选、拖拽与删边都会同步更新画布和对象详情。</p></div></div>
      </div>
    `;
  }

  private fitView(): void {
    if (!this.session) return;
    this.session.focusedCommunity = null;
    this.renderer.setFocus(null);
    this.renderer.fitVisible();
    this.renderCommunityList();
    this.updateZoomReadout();
  }

  private zoomBy(factor: number): void {
    if (!this.session) return;
    this.renderer.zoomBy(factor);
    this.updateZoomReadout();
  }

  private updateZoomReadout(): void {
    const zoom = this.renderer.getViewport().scale;
    const percentage = Math.max(1, Math.round(zoom * 100));
    this.query<HTMLElement>('#zoom-readout').textContent = `${percentage}%`;
  }

  private setDrawer(name: DrawerName): void {
    const left = this.query<HTMLElement>('#left-panel');
    const right = this.query<HTMLElement>('#right-panel');
    const scrim = this.query<HTMLElement>('#drawer-scrim');
    left.classList.toggle('is-open', name === 'left');
    right.classList.toggle('is-open', name === 'right');
    scrim.hidden = name === null;
    document.body.classList.toggle('drawer-open', name !== null);
  }

  private setLoading(loading: boolean, message = ''): void {
    const state = this.query<HTMLElement>('#load-state');
    state.hidden = !loading;
    if (message) this.query<HTMLElement>('#load-message').textContent = message;
    this.host.classList.toggle('is-loading', loading);
    if (!loading) this.host.classList.remove('is-loading');
  }

  private updateReady(firstTime: boolean): void {
    document.body.dataset.ready = 'true';
    this.query<HTMLElement>('#ready-status').textContent = firstTime ? '图谱就绪' : '本地图谱';
    if (firstTime && !this.initialReady) {
      this.initialReady = true;
      document.body.dataset.interactiveAt = performance.now().toFixed(1);
      performance.mark('graph-workbench-interactive');
      this.metrics.longTasks = [];
      this.metrics.frameIntervals = [];
      window.setTimeout(() => document.body.classList.add('has-settled'), 240);
    }
  }

  private handleRender(stats: RenderStats): void {
    this.metrics.renders = stats.nodes >= 0 ? this.renderer.metrics.renders : this.metrics.renders;
    this.metrics.pendingFrames = this.renderer.isPending ? 1 : 0;
    this.metrics.lastFrameMs = stats.drawMs;
    this.metrics.frameIntervals = this.renderer.metrics.frameIntervals;
    this.metrics.visibleNodes = stats.nodes;
    this.metrics.visibleEdges = stats.edges;
    this.updateZoomReadout();
    if (this.latencyStartedAt !== null) {
      const latency = performance.now() - this.latencyStartedAt;
      this.metrics.dragLatencies.push(latency);
      if (this.metrics.dragLatencies.length > 80) this.metrics.dragLatencies.shift();
      this.latencyStartedAt = null;
    }
    if (this.initialReady) {
      document.body.dataset.pendingFrames = '0';
      document.body.dataset.lastDrawMs = stats.drawMs.toFixed(2);
    }
  }

  private beginInteraction(keepAliveMs = 500): void {
    const now = performance.now();
    if (now - this.lastInteractionSampleAt > 450) {
      this.renderer.resetFrameMetrics();
      this.metrics.frameIntervals = [];
      this.metrics.longTasks = [];
      this.metrics.dragLatencies = [];
    }
    this.lastInteractionSampleAt = now;
    this.renderer.keepAlive(keepAliveMs);
    window.clearTimeout(this.interactionEndTimer);
    this.interactionEndTimer = window.setTimeout(() => {
      this.host.classList.remove('is-interacting');
      this.renderer.commitEdgeCache();
    }, 360);
  }

  private bumpInteractionUntilIdle(): void {
    window.clearTimeout(this.interactionEndTimer);
    this.host.classList.add('is-interacting');
    this.interactionEndTimer = window.setTimeout(() => {
      this.host.classList.remove('is-interacting');
      this.renderer.commitEdgeCache();
    }, 300);
  }

  private observeLongTasks(): void {
    if (!('PerformanceObserver' in window)) return;
    try {
      this.longTaskObserver = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (entry.duration >= 50) {
            this.metrics.longTasks.push(entry.duration);
            if (this.metrics.longTasks.length > 80) this.metrics.longTasks.shift();
          }
        }
      });
      this.longTaskObserver.observe({ type: 'longtask', buffered: true });
    } catch {
      this.longTaskObserver = null;
    }
  }

  private showToast(message: string, tone: 'info' | 'success' | 'warning' = 'info'): void {
    const toast = this.query<HTMLElement>('#toast');
    toast.textContent = message;
    toast.dataset.tone = tone;
    toast.classList.add('is-visible');
    window.clearTimeout(this.toastTimer);
    this.toastTimer = window.setTimeout(() => toast.classList.remove('is-visible'), 2300);
  }

  private query<T extends Element>(selector: string): T {
    const element = this.root.querySelector<T>(selector);
    if (!element) throw new Error(`Missing element: ${selector}`);
    return element;
  }

  getMetrics(): WorkbenchMetrics {
    return {
      renders: this.metrics.renders,
      pendingFrames: this.renderer.isPending ? 1 : 0,
      lastFrameMs: this.metrics.lastFrameMs,
      frameIntervals: this.metrics.frameIntervals.slice(),
      longTasks: this.metrics.longTasks.slice(),
      dragLatencies: this.metrics.dragLatencies.slice(),
      visibleNodes: this.metrics.visibleNodes,
      visibleEdges: this.metrics.visibleEdges,
      idle: !this.renderer.isPending
    };
  }

  getPerformanceReport() {
    const metrics = this.getMetrics();
    return {
      ...metrics,
      frameIntervalP95: percentile(metrics.frameIntervals, 0.95),
      dragLatencyP95: percentile(metrics.dragLatencies, 0.95),
      dragLatencyMax: metrics.dragLatencies.length ? Math.max(...metrics.dragLatencies) : 0,
      longTaskMax: metrics.longTasks.length ? Math.max(...metrics.longTasks) : 0
    };
  }

  getGraphState(): unknown {
    if (!this.session) return null;
    return {
      graphId: this.session.data.id,
      name: this.session.data.name,
      nodes: this.session.data.nodes.map((node) => ({ ...node })),
      edges: this.session.data.edges.map((edge) => ({ ...edge })),
      filter: copyFilter(this.session.filter),
      communities: this.session.communities.map((community) => ({ ...community })),
      selection: {
        nodeIds: this.session.selectedNodeIds.slice(),
        edgeId: this.session.selectedEdgeId
      },
      focusedCommunity: this.session.focusedCommunity,
      historySize: this.session.history.length,
      redoSize: this.session.redo.length,
      viewport: this.renderer.getViewport()
    };
  }

  getNodePositions(): Array<{ id: string; dataX: number; dataY: number; screenX: number; screenY: number; community: string }> {
    return this.session?.data.nodes.map((node) => {
      const screen = this.renderer.worldToScreen(node.x, node.y);
      return { id: node.id, dataX: node.x, dataY: node.y, screenX: screen.x, screenY: screen.y, community: node.community };
    }) || [];
  }

  async loadExternalGraph(input: unknown): Promise<void> {
    const data = normalizeGraph(input, null);
    const entry: GraphCatalogEntry = {
      id: data.id,
      name: data.name,
      description: data.description || '外部载入图谱',
      nodeCount: data.nodes.length,
      edgeCount: data.edges.length,
      communityCount: new Set(data.nodes.map((node) => node.community)).size,
      eyebrow: 'EXTERNAL'
    };
    this.catalog = {
      generatedAt: new Date().toISOString(),
      graphs: [entry, ...this.catalog.graphs.filter((graph) => graph.id !== entry.id)]
    };
    this.rawGraphCache.set(entry.id, data);
    this.sessions.delete(entry.id);
    this.populateCatalog();
    await this.selectGraph(entry.id, { fit: true });
  }

  setFilters(filter: Partial<FilterState>): void {
    if (!this.session) return;
    this.beginInteraction();
    const before = copyFilter(this.session.filter);
    if (Array.isArray(filter.types)) {
      const allowed = new Set(this.session.types.map((entry) => entry.type));
      this.session.filter.types = [...new Set(filter.types.filter((type) => allowed.has(type)))];
    }
    if (typeof filter.minStrength === 'number') this.session.filter.minStrength = roundStrength(filter.minStrength);
    if (typeof filter.maxStrength === 'number') this.session.filter.maxStrength = roundStrength(filter.maxStrength);
    if (this.session.filter.minStrength > this.session.filter.maxStrength) {
      const temp = this.session.filter.minStrength;
      this.session.filter.minStrength = this.session.filter.maxStrength;
      this.session.filter.maxStrength = temp;
    }
    this.syncFilterControls();
    this.applyFilter();
    this.pushAction({ kind: 'filter', before, after: copyFilter(this.session.filter) });
  }

  selectNodeById(id: string): boolean {
    if (!this.session) return false;
    const node = this.session.data.nodes.find((candidate) => candidate.id === id);
    if (!node) return false;
    this.session.selectedNodeIds = [id];
    this.session.selectedEdgeId = null;
    this.renderer.setSelection([id], null);
    this.renderInspector();
    return true;
  }

  selectEdgeById(id: string): boolean {
    if (!this.session) return false;
    const edge = this.session.data.edges.find((candidate) => candidate.id === id);
    if (!edge) return false;
    this.session.selectedNodeIds = [];
    this.session.selectedEdgeId = id;
    this.renderer.setSelection([], id);
    this.renderInspector();
    return true;
  }

  selectGraphForApi(id: string): Promise<void> {
    return this.selectGraph(id, { fit: true });
  }

  async waitForIdle(): Promise<void> {
    const deadline = performance.now() + 1300;
    while (performance.now() < deadline) {
      if (!this.renderer.isPending && !this.renderer.isLive && this.dragSettleAt === 0) break;
      await new Promise<void>((resolve) => window.setTimeout(resolve, 40));
    }
    await new Promise<void>((resolve) => requestAnimationFrame(() => requestAnimationFrame(() => resolve())));
  }

  undoAction(): void {
    this.undo();
  }

  redoAction(): void {
    this.redo();
  }

  deleteSelectedEdge(): boolean {
    if (!this.session?.selectedEdgeId) return false;
    const id = this.session.selectedEdgeId;
    this.deleteEdge(id);
    return true;
  }

  fit(): void {
    this.fitView();
  }

  focus(community: string): void {
    if (this.session?.focusedCommunity === community) {
      this.session.focusedCommunity = null;
      this.renderer.setFocus(null);
      this.renderer.fitVisible();
    } else {
      void this.focusCommunity(community);
    }
    this.renderCommunityList();
    this.updateZoomReadout();
  }

  zoom(factor: number): void {
    this.zoomBy(factor);
  }

}

function normalizeGraph(input: unknown, entry: GraphCatalogEntry | null): GraphData {
  const record = input && typeof input === 'object' ? (input as Record<string, unknown>) : {};
  const rawNodes = Array.isArray(record.nodes) ? record.nodes : [];
  const nodes: GraphNode[] = [];
  const nodeIds = new Set<string>();
  rawNodes.forEach((raw, index) => {
    if (!raw || typeof raw !== 'object') return;
    const node = raw as Record<string, unknown>;
    let id = node.id == null ? `n-${index}` : String(node.id);
    while (nodeIds.has(id)) id = `${id}-${index}`;
    nodeIds.add(id);
    const x = Number(node.x);
    const y = Number(node.y);
    nodes.push({
      id,
      name: typeof node.name === 'string' && node.name.length > 0 ? node.name : `节点 ${index + 1}`,
      type: node.type == null || node.type === '' ? '未分类' : String(node.type),
      x: Number.isFinite(x) ? x : (index % 40) * 12,
      y: Number.isFinite(y) ? y : Math.floor(index / 40) * 12,
      community: node.community == null || node.community === '' ? '默认社区' : String(node.community),
      communityLabel: typeof node.communityLabel === 'string' ? node.communityLabel : undefined,
      label: typeof node.label === 'string' ? node.label : undefined
    });
  });
  const nodeIdByIndex = nodes.map((node) => node.id);
  const rawEdges = Array.isArray(record.edges) ? record.edges : [];
  const edges: GraphEdge[] = [];
  const seenEdgeIds = new Set<string>();
  rawEdges.forEach((raw, index) => {
    if (!raw || typeof raw !== 'object') return;
    const edge = raw as Record<string, unknown>;
    const source = resolveEndpoint(edge.source, nodeIds, nodeIdByIndex);
    const target = resolveEndpoint(edge.target, nodeIds, nodeIdByIndex);
    if (!source || !target || source === target) return;
    let id = edge.id == null ? `e-${index}` : String(edge.id);
    while (seenEdgeIds.has(id)) id = `${id}-${index}`;
    seenEdgeIds.add(id);
    const strength = Number(edge.strength);
    edges.push({
      id,
      source,
      target,
      strength: Number.isFinite(strength) ? clamp(strength, 0, 1) : 0.5
    });
  });
  const fallbackId = entry?.id || (typeof record.id === 'string' ? record.id : `graph-${Date.now()}`);
  return {
    id: fallbackId,
    name: entry?.name || (typeof record.name === 'string' ? record.name : '外部图谱'),
    description: typeof record.description === 'string' ? record.description : entry?.description,
    nodes,
    edges
  };
}

function resolveEndpoint(value: unknown, ids: Set<string>, byIndex: string[]): string | null {
  if (typeof value === 'number' && Number.isInteger(value)) return byIndex[value] || null;
  if (value == null) return null;
  const text = String(value);
  if (ids.has(text)) return text;
  const index = Number(text);
  if (Number.isInteger(index)) return byIndex[index] || null;
  return null;
}

function createEmergencyGraph(): GraphData {
  return {
    id: 'single-node',
    name: '单节点样本',
    description: '本地图谱文件不可用时的回退视图。',
    nodes: [
      {
        id: 'fallback-node',
        name: '独立节点 · 资料读取失败时仍可进入画布',
        type: '节点',
        x: 0,
        y: 0,
        community: '回退社区',
        communityLabel: '独立样本'
      }
    ],
    edges: []
  };
}
