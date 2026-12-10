import type {
  AssetRecord,
  DerivedWater,
  NurseryData,
  Pond,
  SwitchMetric,
  Zone,
} from './types';
import { sampleKey, type NurseryIndex } from './data';
import { StaticAssetCache } from './assets';

interface PondView {
  pond: Pond;
  article: HTMLElement;
  code: HTMLElement;
  stageCaption: HTMLElement;
  stageImage: HTMLImageElement;
  stageState: HTMLElement;
  waterLabel: HTMLElement;
  qualityBadge: HTMLElement;
  gapBadge: HTMLElement;
  lastSymbolSource: string;
}

interface ZoneView {
  zone: Zone;
  board: HTMLElement;
  ponds: PondView[];
}

interface LongTaskEntry {
  startTime: number;
  duration: number;
}

export interface NurseryAppMetrics {
  initialReadyAt: number;
  switches: SwitchMetric[];
  longTasks: LongTaskEntry[];
  lastSwitchDuration: number;
}

function node<K extends keyof HTMLElementTagNameMap>(tag: K, className = '', text = ''): HTMLElementTagNameMap[K] {
  const element = document.createElement(tag);
  if (className) element.className = className;
  if (text) element.textContent = text;
  return element;
}

function nextFrame(): Promise<number> {
  return new Promise((resolve) => requestAnimationFrame(resolve));
}

function percent(value: number): string {
  return `${(value * 100).toFixed(4)}%`;
}

function waterLabelText(water: DerivedWater): string {
  if (water.state === 'missing') return '缺测';
  return `${water.healthCode} ${water.healthName}`;
}

export class NurseryApp {
  readonly assets = new StaticAssetCache();
  readonly metrics: NurseryAppMetrics = {
    initialReadyAt: 0,
    switches: [],
    longTasks: [],
    lastSwitchDuration: 0,
  };

  private readonly periodSelect: HTMLSelectElement;
  private readonly zoneSelect: HTMLSelectElement;
  private readonly currentPeriod: HTMLElement;
  private readonly currentZone: HTMLElement;
  private readonly boardTitle: HTMLElement;
  private readonly boardSubtitle: HTMLElement;
  private readonly zoneStats: HTMLElement;
  private readonly qualitySummary: HTMLElement;
  private readonly gridImage: HTMLImageElement;
  private readonly gridPlaceholder: HTMLElement;
  private readonly assetStatus: HTMLElement;
  private readonly zoneLayer: HTMLElement;
  private readonly loadingOverlay: HTMLElement;
  private readonly zoneViews = new Map<string, ZoneView>();
  private readonly pondViews = new Map<string, PondView>();
  private currentPeriodId = '';
  private currentZoneId = '';
  private switchToken = 0;
  private longTaskObserver: PerformanceObserver | null = null;

  constructor(
    private readonly root: HTMLElement,
    readonly data: NurseryData,
    readonly index: NurseryIndex,
  ) {
    root.innerHTML = '';
    root.className = 'nursery-root';

    const shell = node('div', 'app-shell');
    shell.appendChild(this.buildHeader());
    shell.appendChild(this.buildSelectorBar());

    const workspace = node('main', 'workspace');
    const boardPanel = node('section', 'board-panel');
    boardPanel.setAttribute('aria-label', '池区巡视网格');
    boardPanel.appendChild(this.buildBoardHeader());

    const boardStage = node('div', 'board-stage');
    this.gridImage = node('img', 'grid-underlay');
    this.gridImage.alt = '池区坐标网格底图';
    this.gridImage.hidden = true;
    this.gridImage.decoding = 'async';
    boardStage.appendChild(this.gridImage);

    this.gridPlaceholder = node('div', 'grid-placeholder');
    this.gridPlaceholder.innerHTML = '<span class="spinner" aria-hidden="true"></span><span>网格底图载入中</span>';
    boardStage.appendChild(this.gridPlaceholder);

    this.zoneLayer = node('div', 'zone-layer');
    this.zoneLayer.setAttribute('aria-live', 'polite');
    boardStage.appendChild(this.zoneLayer);

    this.loadingOverlay = node('div', 'loading-overlay');
    this.loadingOverlay.innerHTML = '<span class="spinner" aria-hidden="true"></span><span>正在同步本班次育苗资料</span>';
    boardStage.appendChild(this.loadingOverlay);

    boardPanel.appendChild(boardStage);
    boardPanel.appendChild(this.buildBoardFooter());
    workspace.appendChild(boardPanel);
    shell.appendChild(workspace);
    shell.appendChild(this.buildLegend());
    root.appendChild(shell);

    this.periodSelect = root.querySelector('#period-select') as HTMLSelectElement;
    this.zoneSelect = root.querySelector('#zone-select') as HTMLSelectElement;
    this.currentPeriod = root.querySelector('[data-role="current-period"]') as HTMLElement;
    this.currentZone = root.querySelector('[data-role="current-zone"]') as HTMLElement;
    this.boardTitle = root.querySelector('[data-role="board-title"]') as HTMLElement;
    this.boardSubtitle = root.querySelector('[data-role="board-subtitle"]') as HTMLElement;
    this.zoneStats = root.querySelector('[data-role="zone-stats"]') as HTMLElement;
    this.qualitySummary = root.querySelector('[data-role="quality-summary"]') as HTMLElement;
    this.assetStatus = root.querySelector('[data-role="asset-status"]') as HTMLElement;

    this.populateSelectors();
    this.buildZoneBoards();
    this.attachObservers();
    this.bindEvents();
  }

  private buildHeader(): HTMLElement {
    const header = node('header', 'topbar');
    const brand = node('div', 'brand');
    const mark = node('div', 'brand-mark');
    mark.setAttribute('aria-hidden', 'true');
    mark.innerHTML = '<svg viewBox="0 0 36 36"><path d="M7 23c4-8 10-11 16-9 4 1 6 4 7 7-5 5-12 6-19 3l-4-1Z"/><path d="M7 23 3 17c1 4 1 8 0 12l4-6Z"/><circle cx="24" cy="20" r="1.6"/><path d="M12 10c4-2 8-2 11 1" /></svg>';
    const copy = node('div', 'brand-copy');
    copy.appendChild(node('p', 'eyebrow', 'HATCHERY OBSERVATION'));
    copy.appendChild(node('h1', '', '育苗观察台'));
    copy.appendChild(node('p', 'tagline', '本地静态资料 · 班次对照巡视'));
    brand.append(mark, copy);

    const readiness = node('div', 'readiness');
    readiness.innerHTML = '<span class="readiness-dot"></span><span data-role="readiness-text">资料装载中</span>';
    header.append(brand, readiness);
    return header;
  }

  private buildSelectorBar(): HTMLElement {
    const bar = node('section', 'selector-bar');
    bar.setAttribute('aria-label', '时段与池批次选择');

    const periodField = node('label', 'select-field');
    periodField.appendChild(node('span', 'select-label', '巡视时段'));
    const periodSelect = node('select', 'view-select');
    periodSelect.id = 'period-select';
    periodSelect.setAttribute('aria-label', '选择巡视时段');
    periodField.appendChild(periodSelect);

    const zoneField = node('label', 'select-field');
    zoneField.appendChild(node('span', 'select-label', '池批次'));
    const zoneSelect = node('select', 'view-select');
    zoneSelect.id = 'zone-select';
    zoneSelect.setAttribute('aria-label', '选择池批次');
    zoneField.appendChild(zoneSelect);

    const current = node('div', 'current-view');
    current.setAttribute('aria-live', 'polite');
    current.appendChild(node('span', 'current-kicker', '正在查看'));
    const currentPeriod = node('strong', 'current-value');
    currentPeriod.dataset.role = 'current-period';
    const divider = node('span', 'current-divider', '/');
    divider.setAttribute('aria-hidden', 'true');
    const currentZone = node('strong', 'current-value');
    currentZone.dataset.role = 'current-zone';
    current.append(currentPeriod, divider, currentZone);

    bar.append(periodField, zoneField, current);
    return bar;
  }

  private buildBoardHeader(): HTMLElement {
    const header = node('div', 'board-head');
    const titleWrap = node('div', 'board-title-wrap');
    titleWrap.appendChild(node('span', 'board-kicker', '池区网格'));
    const title = node('h2', 'board-title');
    title.dataset.role = 'board-title';
    const subtitle = node('p', 'board-subtitle');
    subtitle.dataset.role = 'board-subtitle';
    titleWrap.append(title, subtitle);

    const stats = node('div', 'zone-stats');
    stats.dataset.role = 'zone-stats';
    stats.setAttribute('aria-live', 'polite');
    header.append(titleWrap, stats);
    return header;
  }

  private buildBoardFooter(): HTMLElement {
    const footer = node('div', 'board-foot');
    const summary = node('div', 'quality-summary');
    summary.dataset.role = 'quality-summary';
    const assetStatus = node('div', 'asset-status');
    assetStatus.dataset.role = 'asset-status';
    footer.append(summary, assetStatus);
    return footer;
  }

  private buildLegend(): HTMLElement {
    const legend = node('footer', 'legend');
    legend.setAttribute('aria-label', '图例');

    const scale = node('div', 'legend-group');
    scale.appendChild(node('span', 'legend-title', '水色健康色阶'));
    for (const entry of this.data.meta.healthScale) {
      const item = node('span', 'legend-item');
      const swatch = node('span', 'legend-swatch');
      swatch.style.setProperty('--swatch', entry.color);
      item.append(swatch, document.createTextNode(`${entry.code} ${entry.name}`));
      scale.appendChild(item);
    }

    const states = node('div', 'legend-group legend-states');
    states.appendChild(this.legendState('missing', '缺测：不进入任何健康色阶'));
    states.appendChild(this.legendState('constant', '恒值：同值达到 75% 以上'));
    legend.append(scale, states);
    return legend;
  }

  private legendState(state: 'missing' | 'constant', text: string): HTMLElement {
    const item = node('span', 'legend-item legend-state');
    item.dataset.legendState = state;
    const swatch = node('span', 'legend-state-swatch');
    item.append(swatch, document.createTextNode(text));
    return item;
  }

  private populateSelectors(): void {
    for (const period of this.data.periods) {
      const option = new Option(`${period.code} · ${period.name}`, period.id);
      this.periodSelect.add(option);
    }
    for (const zone of this.data.zones) {
      const option = new Option(`${zone.code} · ${zone.name}`, zone.id);
      this.zoneSelect.add(option);
    }
  }

  private buildZoneBoards(): void {
    for (const zone of this.data.zones) {
      const board = node('div', 'zone-board');
      board.dataset.zoneId = zone.id;
      board.dataset.zoneCode = zone.code;
      board.dataset.zoneName = zone.name;
      board.style.setProperty('--zone-cols', String(zone.cols));
      board.style.setProperty('--zone-rows', String(zone.rows));
      board.hidden = true;

      const ponds = this.index.pondsByZone.get(zone.id) ?? [];
      const pondViews: PondView[] = [];
      for (const pond of ponds) {
        const view = this.createPondView(pond, zone);
        pondViews.push(view);
        this.pondViews.set(pond.id, view);
        board.appendChild(view.article);
      }

      this.zoneLayer.appendChild(board);
      this.zoneViews.set(zone.id, { zone, board, ponds: pondViews });
    }
  }

  private createPondView(pond: Pond, zone: Zone): PondView {
    const xs = pond.polygon.map(([x]) => x);
    const ys = pond.polygon.map(([, y]) => y);
    const minX = Math.min(...xs);
    const maxX = Math.max(...xs);
    const minY = Math.min(...ys);
    const maxY = Math.max(...ys);

    const article = node('article', 'pond');
    article.dataset.pondId = pond.id;
    article.dataset.pondCode = pond.code;
    article.dataset.zoneId = pond.zoneId;
    article.dataset.row = String(pond.row);
    article.dataset.col = String(pond.col);
    article.dataset.stageCode = pond.stageCode;
    article.dataset.stageName = pond.stageName;
    article.style.left = percent(minX / zone.cols);
    article.style.top = percent(minY / zone.rows);
    article.style.width = percent((maxX - minX) / zone.cols);
    article.style.height = percent((maxY - minY) / zone.rows);
    article.setAttribute('aria-label', `池 ${pond.code}`);

    const top = node('div', 'pond-top');
    const code = node('span', 'pond-code', pond.code);
    const qualityBadge = node('span', 'pond-badge');
    qualityBadge.hidden = true;
    top.append(code, qualityBadge);

    const stage = node('div', 'pond-stage');
    const stageImage = node('img', 'stage-image');
    stageImage.alt = '';
    stageImage.hidden = true;
    stageImage.decoding = 'async';
    const stageState = node('span', 'stage-state');
    const stageCaption = node('span', 'stage-caption');
    stage.append(stageImage, stageState, stageCaption);

    const bottom = node('div', 'pond-bottom');
    const waterDot = node('span', 'water-dot');
    const waterLabel = node('span', 'water-label');
    const gapBadge = node('span', 'gap-badge');
    gapBadge.hidden = true;
    bottom.append(waterDot, waterLabel, gapBadge);

    const waterWash = node('div', 'water-wash');
    article.append(waterWash, top, stage, bottom);

    return {
      pond,
      article,
      code,
      stageCaption,
      stageImage,
      stageState,
      waterLabel,
      qualityBadge,
      gapBadge,
      lastSymbolSource: '',
    };
  }

  private attachObservers(): void {
    if (typeof PerformanceObserver === 'undefined') return;
    try {
      this.longTaskObserver = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          this.metrics.longTasks.push({ startTime: entry.startTime, duration: entry.duration });
        }
      });
      this.longTaskObserver.observe({ type: 'longtask', buffered: true });
    } catch {
      this.longTaskObserver = null;
    }
  }

  private bindEvents(): void {
    this.periodSelect.addEventListener('change', () => {
      this.setView(this.periodSelect.value, this.currentZoneId, 'period');
    });
    this.zoneSelect.addEventListener('change', () => {
      this.setView(this.currentPeriodId, this.zoneSelect.value, 'zone');
    });
  }

  async prepareAssets(): Promise<void> {
    const symbolSources = this.data.stages.map((stage) => stage.image);
    const gridSource = this.data.meta.gridAsset;
    await Promise.all([
      this.assets.preload(gridSource),
      this.assets.preloadMany(symbolSources),
    ]);
    this.applyGrid();
    this.refreshCurrentView();
  }

  private applyGrid(): void {
    const record = this.assets.get(this.data.meta.gridAsset);
    if (record.state === 'loaded' && record.objectUrl) {
      if (this.gridImage.src !== record.objectUrl) this.gridImage.src = record.objectUrl;
      this.gridImage.hidden = false;
      this.gridPlaceholder.hidden = true;
    } else {
      this.gridImage.hidden = true;
      this.gridPlaceholder.hidden = false;
    }
  }

  setInitialView(): Promise<void> {
    const firstPeriod = this.index.periodOrder[this.index.periodOrder.length - 1];
    const firstZone = this.data.zones[0]?.id;
    if (!firstPeriod || !firstZone) throw new Error('育苗资料中没有可用视图');
    const ready = this.setView(firstPeriod, firstZone, 'initial');
    this.loadingOverlay.hidden = true;
    return ready;
  }

  async markFirstReady(): Promise<void> {
    await nextFrame();
    await nextFrame();
    this.root.dataset.ready = 'true';
    this.root.dataset.viewReady = 'true';
    this.root.setAttribute('aria-busy', 'false');
    this.metrics.initialReadyAt = performance.now();
    this.loadingOverlay.hidden = true;
    this.updateReadiness('资料已就绪', true);
    this.updateAssetStatus();
  }

  async setView(periodId: string, zoneId: string, source: 'period' | 'zone' | 'initial' | 'api' = 'api'): Promise<void> {
    const period = this.index.periods.get(periodId);
    const zoneView = this.zoneViews.get(zoneId);
    if (!period || !zoneView) return;

    const startedAt = performance.now();
    this.switchToken += 1;
    const token = this.switchToken;
    this.currentPeriodId = periodId;
    this.currentZoneId = zoneId;

    this.root.dataset.currentPeriodId = period.id;
    this.root.dataset.currentPeriodCode = period.code;
    this.root.dataset.currentPeriodName = period.name;
    this.root.dataset.currentZoneId = zoneView.zone.id;
    this.root.dataset.currentZoneCode = zoneView.zone.code;
    this.root.dataset.currentZoneName = zoneView.zone.name;
    this.root.dataset.viewReady = 'false';
    this.root.setAttribute('aria-busy', 'true');

    this.periodSelect.value = period.id;
    this.zoneSelect.value = zoneView.zone.id;
    this.currentPeriod.textContent = `${period.code} · ${period.name}`;
    this.currentZone.textContent = `${zoneView.zone.code} · ${zoneView.zone.name}`;
    this.currentPeriod.title = `${period.code} ${period.name}`;
    this.currentZone.title = `${zoneView.zone.code} ${zoneView.zone.name}`;
    this.boardTitle.textContent = `${zoneView.zone.code} · ${zoneView.zone.name}`;
    this.boardSubtitle.textContent = `${period.code} · ${period.name} · ${period.shift}`;

    for (const [id, view] of this.zoneViews) view.board.hidden = id !== zoneView.zone.id;
    this.updateZone(zoneView, period.id);

    const finishedAt = performance.now();
    const immediateDuration = finishedAt - startedAt;
    this.metrics.lastSwitchDuration = immediateDuration;
    this.root.dataset.lastSwitchMs = immediateDuration.toFixed(2);

    await nextFrame();
    await nextFrame();
    if (token !== this.switchToken) return;

    const readyAt = performance.now();
    const metric: SwitchMetric = {
      periodId,
      zoneId,
      duration: readyAt - startedAt,
      requestedAt: startedAt,
      readyAt,
    };
    this.metrics.switches.push(metric);
    this.root.dataset.viewReady = 'true';
    this.root.dataset.viewToken = String(token);
    this.root.dataset.switchMs = metric.duration.toFixed(2);
    this.root.dataset.switchSource = source;
    this.root.setAttribute('aria-busy', 'false');
    this.dispatchViewReady(metric);
  }

  private dispatchViewReady(metric: SwitchMetric): void {
    window.dispatchEvent(new CustomEvent('nursery:view-ready', { detail: metric }));
  }

  refreshCurrentView(): void {
    const zoneView = this.zoneViews.get(this.currentZoneId);
    if (zoneView && this.currentPeriodId) this.updateZone(zoneView, this.currentPeriodId);
    this.updateAssetStatus();
  }

  private updateZone(zoneView: ZoneView, periodId: string): void {
    let normal = 0;
    let constant = 0;
    let missing = 0;
    let partialGap = 0;

    for (const view of zoneView.ponds) {
      const key = sampleKey(view.pond.id, periodId);
      const water = this.index.samples.get(key) ?? this.missingWater(view.pond.id, periodId);
      if (water.state === 'normal') normal += 1;
      else if (water.state === 'constant') constant += 1;
      else missing += 1;
      if (water.state !== 'missing' && water.missingCount > 0) partialGap += 1;
      this.updatePond(view, periodId, water);
    }

    const total = zoneView.ponds.length;
    this.zoneStats.textContent = `${total} 池 · 正常 ${normal} · 恒值 ${constant} · 缺测 ${missing}`;
    this.qualitySummary.textContent = `样本状态 ${normal + constant + missing}/${total} 条已归入正常、恒值与缺测三类` + (partialGap ? ` · ${partialGap} 池含缺测段` : '');
    this.root.dataset.zonePondCount = String(total);
    this.root.dataset.normalCount = String(normal);
    this.root.dataset.constantCount = String(constant);
    this.root.dataset.missingCount = String(missing);
    this.root.dataset.partialGapCount = String(partialGap);
  }

  private missingWater(pondId: string, periodId: string): DerivedWater {
    return {
      pondId,
      periodId,
      state: 'missing',
      healthClass: null,
      healthCode: null,
      healthName: null,
      healthColor: null,
      mean: null,
      validCount: 0,
      sampleCount: 0,
      missingCount: 0,
      missingSegments: 0,
      constantRatio: 0,
      constantValue: null,
      collected: false,
      reason: '本时段无可用水色样本',
    };
  }

  private updatePond(view: PondView, periodId: string, water: DerivedWater): void {
    const { article } = view;
    article.dataset.periodId = periodId;
    article.dataset.waterState = water.state;
    article.dataset.healthClass = water.healthClass === null ? '' : String(water.healthClass);
    article.dataset.healthCode = water.healthCode ?? '';
    article.dataset.healthName = water.healthName ?? '';
    article.dataset.validCount = String(water.validCount);
    article.dataset.sampleCount = String(water.sampleCount);
    article.dataset.missingCount = String(water.missingCount);
    article.dataset.constantRatio = water.constantRatio.toFixed(4);
    article.dataset.qualityLabel = water.state === 'missing' ? '缺测' : water.state === 'constant' ? '恒值' : '正常';

    if (water.state === 'missing') {
      article.style.setProperty('--water-color', '#526461');
      article.style.setProperty('--water-soft', 'rgba(82, 100, 97, 0.18)');
      view.waterLabel.textContent = '缺测';
      view.qualityBadge.textContent = '缺测';
      view.qualityBadge.dataset.badge = 'missing';
      view.qualityBadge.hidden = false;
    } else {
      const color = water.healthColor ?? '#55e68b';
      article.style.setProperty('--water-color', color);
      article.style.setProperty('--water-soft', `${color}24`);
      view.waterLabel.textContent = waterLabelText(water);
      view.qualityBadge.textContent = water.state === 'constant' ? '恒值' : '';
      view.qualityBadge.dataset.badge = water.state;
      view.qualityBadge.hidden = water.state !== 'constant';
    }

    if (water.state !== 'missing' && water.missingCount > 0) {
      view.gapBadge.textContent = `缺测段 ${water.missingCount}h`;
      view.gapBadge.hidden = false;
    } else {
      view.gapBadge.hidden = true;
    }

    const stage = this.index.stages.get(view.pond.stageCode);
    const source = stage?.image ?? '';
    const record: AssetRecord = source
      ? this.assets.get(source)
      : { source: '', state: 'missing', requestCount: 0, responseBytes: 0, objectUrl: null, error: '' };
    article.dataset.symbolState = record.state;
    article.dataset.symbolSource = source;
    article.dataset.stageName = stage?.name ?? view.pond.stageName;

    if (record.state === 'loaded' && record.objectUrl) {
      if (view.lastSymbolSource !== source || view.stageImage.src !== record.objectUrl) {
        view.stageImage.src = record.objectUrl;
        view.lastSymbolSource = source;
      }
      view.stageImage.hidden = false;
      view.stageImage.alt = `${view.pond.stageName}阶段符号`;
      view.stageState.hidden = true;
      view.stageState.textContent = '';
      view.stageCaption.textContent = view.pond.stageName;
      view.stageCaption.dataset.state = 'loaded';
    } else if (record.state === 'pending') {
      view.stageImage.hidden = true;
      view.stageState.hidden = false;
      view.stageState.textContent = '图样载入中';
      view.stageState.dataset.state = 'pending';
      view.stageCaption.textContent = view.pond.stageName;
    } else {
      view.stageImage.hidden = true;
      view.stageState.hidden = false;
      view.stageState.textContent = record.state === 'error' ? '图样载入失败' : '缺图样';
      view.stageState.dataset.state = record.state;
      view.stageCaption.textContent = `${record.state === 'error' ? '载入失败' : '缺图样'} · ${view.pond.stageName}`;
      view.stageCaption.dataset.state = record.state;
    }

    const qualityText = water.state === 'missing'
      ? `${view.pond.code}：本时段缺测，不呈现健康色阶`
      : `${view.pond.code}：${water.healthCode} ${water.healthName}，${water.state === 'constant' ? '恒值' : '正常'}` +
        (water.missingCount ? `，含 ${water.missingCount} 小时缺测段` : '');
    article.setAttribute('aria-label', `${qualityText}；阶段 ${view.pond.stageName}，${record.state === 'loaded' ? '图样已就绪' : record.state === 'pending' ? '图样载入中' : record.state === 'error' ? '图样载入失败' : '资料无图样'}`);
  }

  private updateAssetStatus(): void {
    const snapshot = this.assets.snapshot();
    this.assetStatus.textContent = `本地图样 ${snapshot.loadedCount} 项 · 单次取回 · 重复取回 ${snapshot.repeatRequestCount} 次`;
    this.root.dataset.assetRequests = String(snapshot.requestCount);
    this.root.dataset.assetBytes = String(snapshot.responseBytes);
    this.root.dataset.repeatAssetRequests = String(snapshot.repeatRequestCount);
  }

  private updateReadiness(text: string, ready: boolean): void {
    const readiness = this.root.querySelector('[data-role="readiness-text"]');
    if (readiness) readiness.textContent = text;
    const shell = this.root.querySelector<HTMLElement>('.readiness');
    if (shell) shell.dataset.ready = ready ? 'true' : 'false';
  }

  getViewState(): {
    periodId: string;
    zoneId: string;
    periodCode: string;
    periodName: string;
    zoneCode: string;
    zoneName: string;
  } {
    const period = this.index.periods.get(this.currentPeriodId);
    const zone = this.index.zones.get(this.currentZoneId);
    return {
      periodId: this.currentPeriodId,
      zoneId: this.currentZoneId,
      periodCode: period?.code ?? '',
      periodName: period?.name ?? '',
      zoneCode: zone?.code ?? '',
      zoneName: zone?.name ?? '',
    };
  }

  getPondView(pondId: string): PondView | undefined {
    return this.pondViews.get(pondId);
  }

  dispose(): void {
    this.longTaskObserver?.disconnect();
  }
}
