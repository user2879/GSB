import type {
  AtlasApi,
  AtlasMetrics,
  CacheManifest,
  CardImageState,
  CatalogDocument,
  FilterSample,
  KeyDefinition,
  OfflineReadiness,
  Species,
  ViewerImageState,
  ViewerSample,
} from './types';

const TRANSPARENT_IMAGE = 'data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==';
const CACHE_PREFIX = 'field-species-atlas-shell-';

function node<K extends keyof HTMLElementTagNameMap>(
  tag: K,
  className = '',
  text = '',
): HTMLElementTagNameMap[K] {
  const element = document.createElement(tag);
  if (className) element.className = className;
  if (text) element.textContent = text;
  return element;
}

function nextFrame(): Promise<void> {
  return new Promise((resolve) => requestAnimationFrame(() => resolve()));
}

export class AtlasApp implements AtlasApi {
  readonly ready = true as const;
  readonly document: CatalogDocument;
  readonly manifest: CacheManifest;
  readonly offlineReady: Promise<OfflineReadiness>;
  readonly metrics: AtlasMetrics = {
    initialReadyAt: 0,
    renderedRowCount: 0,
    filters: [],
    viewerOpens: [],
    viewerCloses: [],
  };

  private readonly root: HTMLElement;
  private readonly filterGroups: HTMLElement;
  private readonly activeFilter: HTMLElement;
  private readonly resultCount: HTMLElement;
  private readonly listScroll: HTMLElement;
  private readonly listSpacer: HTMLElement;
  private readonly cacheStatus: HTMLElement;
  private readonly viewer: HTMLElement;
  private readonly viewerImage: HTMLImageElement;
  private readonly viewerFallback: HTMLElement;
  private readonly viewerIdentity: HTMLElement;
  private readonly viewerName: HTMLElement;
  private readonly viewerVersion: HTMLElement;
  private readonly viewerDescription: HTMLElement;
  private readonly viewerKeys: HTMLElement;
  private readonly activeFilters = new Map<string, string>();
  private readonly speciesById: Map<string, Species>;
  private readonly keyById: Map<string, KeyDefinition>;
  private filteredSpecies: Species[];
  private renderedStart = -1;
  private renderedEnd = -1;
  private renderPending = false;
  private viewerToken = 0;

  constructor(root: HTMLElement, document: CatalogDocument, manifest: CacheManifest) {
    this.root = root;
    this.document = document;
    this.manifest = manifest;
    this.filteredSpecies = document.species.slice();
    this.speciesById = new Map(document.species.map((species) => [species.id, species]));
    this.keyById = new Map(document.keySchema.map((key) => [key.id, key]));

    this.filterGroups = root.querySelector('#filter-groups') as HTMLElement;
    this.activeFilter = root.querySelector('#active-filter') as HTMLElement;
    this.resultCount = root.querySelector('#result-count') as HTMLElement;
    this.listScroll = root.querySelector('#list-scroll') as HTMLElement;
    this.listSpacer = root.querySelector('#list-spacer') as HTMLElement;
    this.cacheStatus = root.querySelector('#cache-status') as HTMLElement;
    this.viewer = documentQuery('#viewer');
    this.viewerImage = documentQuery('#viewer-image');
    this.viewerFallback = documentQuery('#viewer-fallback');
    this.viewerIdentity = documentQuery('#viewer-identity');
    this.viewerName = documentQuery('#viewer-name');
    this.viewerVersion = documentQuery('#viewer-version');
    this.viewerDescription = documentQuery('#viewer-description');
    this.viewerKeys = documentQuery('#viewer-keys');

    this.buildHeader();
    this.buildFilters();
    this.bindEvents();
    this.applyFilter(false);
    this.offlineReady = this.prepareOfflineCache();
  }

  get filtered(): Species[] {
    return this.filteredSpecies;
  }

  getMetrics(): AtlasMetrics {
    return this.metrics;
  }

  async resetFilters(): Promise<FilterSample | null> {
    if (this.activeFilters.size === 0) {
      this.applyFilter(true);
      return null;
    }
    this.activeFilters.clear();
    return this.commitFilter('', '', performance.now());
  }

  async setFilter(keyId: string, value: string): Promise<FilterSample | null> {
    const key = this.keyById.get(keyId);
    if (!key) return null;
    if (value && !key.options.includes(value)) return null;
    const startedAt = performance.now();
    if (!value || this.activeFilters.get(keyId) === value) this.activeFilters.delete(keyId);
    else this.activeFilters.set(keyId, value);
    return this.commitFilter(keyId, value, startedAt);
  }

  async openViewer(speciesId: string): Promise<ViewerSample> {
    const species = this.speciesById.get(speciesId);
    const startedAt = performance.now();
    if (!species) {
      return { speciesId, startedAt, durationMs: performance.now() - startedAt, imageState: 'unavailable' };
    }
    const token = ++this.viewerToken;
    this.populateViewer(species);
    this.viewer.hidden = false;
    this.viewer.dataset.viewerState = 'open';
    this.root.dataset.viewerOpen = species.id;

    if (!species.image) {
      this.setViewerImageState('missing');
      await nextFrame();
      const sample = { speciesId, startedAt, durationMs: performance.now() - startedAt, imageState: 'missing' as const };
      this.metrics.viewerOpens.push(sample);
      return sample;
    }

    const imagePath = species.image.path;
    this.setViewerImageState('pending');
    return new Promise<ViewerSample>((resolve) => {
      let settled = false;
      const finish = async (imageState: Extract<ViewerImageState, 'loaded' | 'unavailable'>) => {
        if (settled || token !== this.viewerToken) return;
        settled = true;
        if (imageState === 'loaded') await this.viewerImage.decode().catch(() => undefined);
        if (token !== this.viewerToken) return;
        this.setViewerImageState(imageState);
        await nextFrame();
        const sample = { speciesId, startedAt, durationMs: performance.now() - startedAt, imageState };
        this.metrics.viewerOpens.push(sample);
        resolve(sample);
      };
      this.viewerImage.onload = () => void finish('loaded');
      this.viewerImage.onerror = () => void finish('unavailable');
      this.viewerImage.hidden = false;
      this.viewerFallback.hidden = true;
      this.viewerImage.src = imagePath;
      if (this.viewerImage.complete) {
        if (this.viewerImage.naturalWidth > 0) void finish('loaded');
        else if (this.viewerImage.src !== TRANSPARENT_IMAGE) void finish('unavailable');
      }
    });
  }

  async closeViewer(): Promise<ViewerSample> {
    const startedAt = performance.now();
    const speciesId = this.viewer.dataset.viewerId ?? '';
    ++this.viewerToken;
    this.viewer.hidden = true;
    this.viewer.dataset.viewerState = 'closed';
    delete this.root.dataset.viewerOpen;
    this.viewerImage.onload = null;
    this.viewerImage.onerror = null;
    this.viewerImage.hidden = true;
    this.viewerImage.removeAttribute('alt');
    this.viewerImage.src = TRANSPARENT_IMAGE;
    this.viewerFallback.hidden = true;
    await nextFrame();
    const sample = { speciesId, startedAt, durationMs: performance.now() - startedAt, imageState: 'closed' as const };
    this.metrics.viewerCloses.push(sample);
    return sample;
  }

  private buildHeader(): void {
    const subtitle = this.root.querySelector('#catalog-subtitle') as HTMLElement;
    subtitle.textContent = `${this.document.catalogId} · ${this.document.species.length} 个物种 · ${this.document.meta.imageResourceCount} 个本地图片版本`;
    (this.root.querySelector('#catalog-status') as HTMLElement).textContent = '本地资料已校验';
  }

  private buildFilters(): void {
    this.filterGroups.replaceChildren();
    for (const key of this.document.keySchema) {
      const group = node('div', 'filter-group');
      group.dataset.keyId = key.id;
      const label = node('div', 'filter-label');
      label.append(document.createTextNode(key.label));
      if (key.singleton) label.append(node('span', 'singleton-badge', '唯一值'));
      group.append(label);
      const chips = node('div', 'chip-row');
      chips.append(this.makeChip(key, '', '全部'));
      for (const option of key.options) chips.append(this.makeChip(key, option, option));
      group.append(chips);
      this.filterGroups.append(group);
    }
    this.syncChipStates();
  }

  private makeChip(key: KeyDefinition, value: string, text: string): HTMLButtonElement {
    const chip = node('button', 'chip', text);
    chip.type = 'button';
    chip.dataset.keyId = key.id;
    chip.dataset.value = value;
    chip.setAttribute('role', 'radio');
    chip.setAttribute('aria-checked', 'false');
    return chip;
  }

  private bindEvents(): void {
    this.filterGroups.addEventListener('click', (event) => {
      const chip = (event.target as HTMLElement).closest<HTMLButtonElement>('.chip');
      if (!chip) return;
      void this.setFilter(chip.dataset.keyId ?? '', chip.dataset.value ?? '');
    });
    (this.root.querySelector('#reset-filter') as HTMLButtonElement).addEventListener('click', () => {
      void this.resetFilters();
    });
    this.activeFilter.addEventListener('click', (event) => {
      const clear = (event.target as HTMLElement).closest<HTMLButtonElement>('[data-clear-key]');
      if (clear) void this.setFilter(clear.dataset.clearKey ?? '', '');
    });
    this.listScroll.addEventListener('scroll', () => this.scheduleRender(), { passive: true });
    (this.root.querySelector('#list-spacer') as HTMLElement).addEventListener('click', (event) => {
      const trigger = (event.target as HTMLElement).closest<HTMLElement>('[data-open-viewer]');
      if (trigger?.dataset.openViewer) void this.openViewer(trigger.dataset.openViewer);
    });
    this.viewer.addEventListener('click', (event) => {
      if ((event.target as HTMLElement).closest('[data-close-viewer]')) void this.closeViewer();
    });
    document.addEventListener('keydown', (event) => {
      if (event.key === 'Escape' && !this.viewer.hidden) void this.closeViewer();
    });
  }

  private commitFilter(keyId: string, value: string, startedAt: number): Promise<FilterSample | null> {
    this.applyFilter(true);
    const signature = this.document.keySchema
      .filter((key) => this.activeFilters.has(key.id))
      .map((key) => `${key.id}=${this.activeFilters.get(key.id) ?? ''}`)
      .join('|');
    this.root.dataset.activeSignature = signature;
    this.root.dataset.filterReady = 'true';
    this.syncChipStates();
    this.renderActiveFilters();
    const sample: FilterSample = { keyId, value, startedAt, stableMs: 0 };
    this.metrics.filters.push(sample);
    return new Promise((resolve) => {
      requestAnimationFrame(() => requestAnimationFrame(() => {
        sample.stableMs = performance.now() - startedAt;
        resolve(sample);
      }));
    });
  }

  private applyFilter(resetScroll: boolean): void {
    this.filteredSpecies = this.activeFilters.size === 0
      ? this.document.species.slice()
      : this.document.species.filter((species) =>
        [...this.activeFilters].every(([keyId, value]) => species.keys[keyId] === value));
    this.renderedStart = -1;
    this.renderedEnd = -1;
    if (resetScroll) this.listScroll.scrollTop = 0;
    this.renderWindow(true);
    this.updateResultSummary();
  }

  private updateResultSummary(): void {
    const total = this.document.species.length;
    const count = this.filteredSpecies.length;
    this.resultCount.textContent = `显示 ${count} / ${total} 种`;
    this.root.dataset.resultCount = String(count);
  }

  private syncChipStates(): void {
    for (const chip of this.filterGroups.querySelectorAll<HTMLButtonElement>('.chip')) {
      const keyId = chip.dataset.keyId ?? '';
      const value = chip.dataset.value ?? '';
      const active = value === '' ? !this.activeFilters.has(keyId) : this.activeFilters.get(keyId) === value;
      chip.setAttribute('aria-checked', String(active));
      chip.classList.toggle('is-active', active);
    }
  }

  private renderActiveFilters(): void {
    this.activeFilter.replaceChildren();
    if (this.activeFilters.size === 0) {
      this.activeFilter.append(node('span', 'filter-hint', '未选择识别键，显示全部物种'));
      return;
    }
    for (const key of this.document.keySchema) {
      const value = this.activeFilters.get(key.id);
      if (!value) continue;
      const item = node('span', 'active-filter-item');
      item.append(document.createTextNode(`${key.label}：${value} `));
      const clear = node('button', 'active-clear', '×');
      clear.type = 'button';
      clear.dataset.clearKey = key.id;
      clear.setAttribute('aria-label', `清除${key.label}筛选`);
      item.append(clear);
      this.activeFilter.append(item);
    }
  }

  private scheduleRender(): void {
    if (this.renderPending) return;
    this.renderPending = true;
    requestAnimationFrame(() => {
      this.renderPending = false;
      this.renderWindow(false);
    });
  }

  private renderWindow(reset: boolean): void {
    const count = this.filteredSpecies.length;
    if (count === 0) {
      this.listSpacer.style.height = '100%';
      this.listSpacer.replaceChildren(node('div', 'empty-state', '没有符合当前识别键组合的物种。请清除一个条件后重试。'));
      this.metrics.renderedRowCount = 0;
      return;
    }
    const rowHeight = this.rowHeight();
    const viewportHeight = Math.max(this.listScroll.clientHeight, 360);
    const overscan = 8;
    let start = reset ? 0 : Math.max(0, Math.floor(this.listScroll.scrollTop / rowHeight) - overscan);
    let end = Math.min(count, Math.ceil((this.listScroll.scrollTop + viewportHeight) / rowHeight) + overscan);
    const minimumWindow = window.innerWidth <= 760 ? 20 : 32;
    end = Math.min(count, Math.max(end, start + minimumWindow));
    if (end - start < minimumWindow) start = Math.max(0, end - minimumWindow);
    if (!reset && start === this.renderedStart && end === this.renderedEnd) return;
    this.renderedStart = start;
    this.renderedEnd = end;
    this.listSpacer.style.height = `${count * rowHeight}px`;
    const fragment = document.createDocumentFragment();
    for (let index = start; index < end; index += 1) {
      fragment.append(this.buildRow(this.filteredSpecies[index], index, rowHeight));
    }
    this.listSpacer.replaceChildren(fragment);
    this.metrics.renderedRowCount = end - start;
  }

  private rowHeight(): number {
    const raw = getComputedStyle(document.documentElement).getPropertyValue('--row-height');
    return Number.parseFloat(raw) || 126;
  }

  private buildRow(species: Species, index: number, rowHeight: number): HTMLElement {
    const row = node('article', 'species-row');
    row.dataset.speciesId = species.id;
    row.style.transform = `translateY(${index * rowHeight}px)`;
    row.style.height = `${rowHeight - 1}px`;

    const media = node('div', 'card-media');
    const state: CardImageState = species.image ? 'pending' : 'missing';
    media.dataset.imageState = state;
    if (species.image) {
      const image = node('img', 'card-image');
      image.alt = `${species.name}的本地图片`;
      image.decoding = 'async';
      image.loading = 'eager';
      image.src = `/${species.image.path}`;
      image.addEventListener('load', () => {
        if (media.isConnected) media.dataset.imageState = 'loaded';
      }, { once: true });
      image.addEventListener('error', () => {
        if (!media.isConnected) return;
        media.dataset.imageState = 'unavailable';
        image.hidden = true;
        const fallback = media.querySelector('.media-fallback');
        if (fallback) fallback.textContent = '图片不可用';
      }, { once: true });
      const fallback = node('span', 'media-fallback', '图片载入中');
      media.append(image, fallback);
      if (image.complete) {
        if (image.naturalWidth > 0) media.dataset.imageState = 'loaded';
        else media.dataset.imageState = 'unavailable';
      }
    } else {
      const mark = node('span', 'no-image-mark', '▧');
      const fallback = node('span', 'media-fallback', '资料无图');
      media.append(mark, fallback);
    }

    const body = node('div', 'card-body');
    const identity = node('div', 'card-identity', species.id);
    const name = node('h3', 'card-name', species.name);
    const keys = node('div', 'card-keys');
    for (const key of this.document.keySchema) {
      const chip = node('span', 'key-chip', `${key.label}${species.keys[key.id]}`);
      chip.dataset.keyId = key.id;
      keys.append(chip);
    }
    const version = node('div', 'card-version', species.image ? `图片版本 ${species.image.version}` : '图片版本 · 资料无图');
    body.append(identity, name, keys, version);

    const action = node('button', 'review-button', '核对');
    action.type = 'button';
    action.dataset.openViewer = species.id;
    row.append(media, body, action);
    return row;
  }

  private populateViewer(species: Species): void {
    this.viewer.dataset.viewerId = species.id;
    this.viewerIdentity.textContent = species.id;
    this.viewerName.textContent = species.name;
    this.viewerVersion.textContent = species.image ? species.image.version : '无版本（资料无图）';
    this.viewerDescription.textContent = species.offlineDescription;
    this.viewerKeys.replaceChildren();
    for (const key of this.document.keySchema) {
      const chip = node('span', 'key-chip', `${key.label}${species.keys[key.id]}`);
      chip.dataset.keyId = key.id;
      this.viewerKeys.append(chip);
    }
    this.viewerImage.alt = species.image ? `${species.name}的本地图片` : '';
  }

  private setViewerImageState(state: ViewerImageState): void {
    this.viewer.dataset.viewerImageState = state;
    const hasImage = state === 'pending' || state === 'loaded';
    this.viewerImage.hidden = !hasImage;
    this.viewerFallback.hidden = hasImage;
    if (state === 'pending') this.viewerFallback.textContent = '正在读取本地图片…';
    if (state === 'unavailable') {
      this.viewerFallback.textContent = '图片无法取得，已保留物种编号与识别键；不会以其他物种图片顶替。';
    }
    if (state === 'missing') {
      this.viewerFallback.textContent = '资料无图：该物种没有可核对的本地图片，请按编号与识别键登记。';
      this.viewerImage.src = TRANSPARENT_IMAGE;
    }
  }

  private async prepareOfflineCache(): Promise<OfflineReadiness> {
    const cacheName = this.manifest.cacheName;
    const required = [
      '/index.html',
      '/species.json',
      '/cache-manifest.json',
      ...this.manifest.resources.filter((resource) => resource.kind === 'image').map((resource) => `/${resource.path}`),
    ];
    if (!('serviceWorker' in navigator) || !('caches' in window)) {
      this.cacheStatus.textContent = '浏览器不支持离线缓存';
      return { ok: false, cacheName, cached: 0, missing: required };
    }
    try {
      await navigator.serviceWorker.register('/sw.js', { scope: '/' });
      await navigator.serviceWorker.ready;
      const deadline = performance.now() + 30_000;
      while (performance.now() < deadline) {
        const names = await caches.keys();
        if (names.some((name) => name.startsWith(CACHE_PREFIX))) {
          const cache = await caches.open(cacheName);
          const matches = await Promise.all(required.map((path) => cache.match(new URL(path, location.origin).href, { ignoreSearch: true })));
          const missing = required.filter((_path, index) => !matches[index]);
          if (missing.length === 0) {
            this.cacheStatus.textContent = '离线缓存已声明';
            this.root.dataset.offlineReady = 'true';
            return { ok: true, cacheName, cached: required.length, missing: [] };
          }
        }
        await new Promise((resolve) => setTimeout(resolve, 120));
      }
      this.cacheStatus.textContent = '离线缓存待完成';
      return { ok: false, cacheName, cached: 0, missing: required };
    } catch {
      this.cacheStatus.textContent = '离线缓存不可用';
      return { ok: false, cacheName, cached: 0, missing: required };
    }
  }
}

function documentQuery<T extends HTMLElement>(selector: string): T {
  const element = document.querySelector<T>(selector);
  if (!element) throw new Error(`页面缺少元素：${selector}`);
  return element;
}

export function markInteractive(root: HTMLElement, app: AtlasApp): void {
  const readyAt = performance.now();
  app.metrics.initialReadyAt = readyAt;
  root.dataset.ready = 'true';
  root.dataset.interactiveMs = readyAt.toFixed(0);
  root.dataset.filterReady = 'true';
  root.dataset.activeSignature = '';
  root.setAttribute('aria-busy', 'false');
}
