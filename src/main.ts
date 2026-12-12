import './style.css';
import bootstrapData from './generated/bootstrap.json';
import type {
  BootstrapData,
  CatalogIndex,
  SheetIndexEntry,
  SheetPayload,
  Thumbnail,
  Volume,
} from './types';

const bootstrap = bootstrapData as BootstrapData;
const grid = element<HTMLDivElement>('volume-grid');
const searchForm = element<HTMLFormElement>('search-form');
const searchInput = element<HTMLInputElement>('sheet-input');
const searchButton = element<HTMLButtonElement>('search-button');
const searchOptions = element<HTMLDataListElement>('sheet-options');
const statusLine = element<HTMLParagraphElement>('status');
const resultCount = element<HTMLParagraphElement>('result-count');
const resultsTitle = element<HTMLHeadingElement>('results-title');
const reader = element<HTMLElement>('reader');
const readerClose = element<HTMLButtonElement>('reader-close');
const readerTitle = element<HTMLHeadingElement>('reader-title');
const readerMeta = element<HTMLParagraphElement>('reader-meta');
const readerDescription = element<HTMLParagraphElement>('reader-description');
const readerStage = element<HTMLDivElement>('reader-stage');
const readerThumbTitle = element<HTMLParagraphElement>('reader-thumb-title');
const readerThumbStrip = element<HTMLDivElement>('reader-thumb-strip');
const previousThumb = element<HTMLButtonElement>('prev-thumb');
const nextThumb = element<HTMLButtonElement>('next-thumb');
const previousVolume = element<HTMLButtonElement>('prev-volume');
const nextVolume = element<HTMLButtonElement>('next-volume');

const volumeCache = new Map<string, Volume>();
const sheetCache = new Map<string, SheetPayload>();
let catalogIndex: CatalogIndex | null = null;
let indexPromise: Promise<CatalogIndex> | null = null;
let currentVolumes: Volume[] = [];
let currentReaderVolume: Volume | null = null;
let currentThumbnail = 0;
let searchSequence = 0;
let navigationSequence = 0;
const metrics: NonNullable<Window['__COLLECTION_ATLAS_METRICS__']> = {};
window.__COLLECTION_ATLAS_METRICS__ = metrics;

function element<T extends HTMLElement>(id: string): T {
  const found = document.getElementById(id);
  if (!found) throw new Error(`Missing required element #${id}`);
  return found as T;
}

function normalizeSheetKey(value: string): string {
  return value.normalize('NFKC').replace(/\s+/g, '').toUpperCase();
}

function make(tag: string, className?: string, text?: string): HTMLElement {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function descriptionText(volume: Volume): string {
  return volume.description.trim().length > 0
    ? volume.description
    : '卷册说明为空：馆方原始资料未提供文字说明。';
}

function thumbnailTitle(thumbnail: Thumbnail): string {
  return thumbnail.title || `第${thumbnail.ordinal + 1}幅缩略图`;
}

function setStatus(message: string, busy = false): void {
  statusLine.textContent = message;
  statusLine.dataset.busy = busy ? 'true' : 'false';
}

function makeImage(thumbnail: Thumbnail, className: string): { wrap: HTMLElement; image: HTMLImageElement } {
  const wrap = make('span', className) as HTMLElement;
  wrap.dataset.thumbnailId = thumbnail.id;
  const placeholder = make('span', 'thumbnail-placeholder', '缩略图占位');
  placeholder.dataset.testid = 'thumbnail-placeholder';
  const image = document.createElement('img');
  image.src = thumbnail.src ?? '';
  image.alt = thumbnailTitle(thumbnail);
  image.width = 320;
  image.height = 220;
  image.loading = className === 'reader-image-wrap' ? 'eager' : 'lazy';
  image.decoding = 'async';
  image.dataset.thumbnailId = thumbnail.id;
  const fallback = make('span', 'thumbnail-fallback', '缩略图缺失');
  fallback.dataset.testid = 'thumbnail-error-fallback';
  fallback.hidden = true;
  wrap.append(placeholder, image, fallback);
  image.addEventListener('load', () => {
    wrap.dataset.loaded = 'true';
  });
  image.addEventListener('error', () => {
    image.hidden = true;
    fallback.hidden = false;
    fallback.dataset.testid = 'thumbnail-missing';
    wrap.dataset.failed = 'true';
    wrap.setAttribute('aria-label', `${thumbnailTitle(thumbnail)}：缩略图无法加载`);
  });
  return { wrap, image };
}

function createThumbnailFigure(thumbnail: Thumbnail, volume: Volume): HTMLElement {
  const figure = make('figure', 'card-thumbnail');
  figure.dataset.thumbnailIndex = String(thumbnail.ordinal);
  figure.dataset.volumeId = volume.id;
  figure.dataset.testid = 'thumbnail';
  if (thumbnail.missing || !thumbnail.src) {
    figure.dataset.missing = 'true';
    const missing = make('span', 'thumbnail-placeholder is-missing', '缩略图缺失');
    missing.dataset.testid = 'thumbnail-missing';
    missing.setAttribute('role', 'img');
    missing.setAttribute('aria-label', `${thumbnailTitle(thumbnail)}：馆方资料标记为缩略图缺失`);
    figure.append(missing);
  } else {
    const { wrap } = makeImage(thumbnail, 'thumbnail-image-wrap');
    figure.append(wrap);
  }
  const caption = make('figcaption', 'sr-only', thumbnailTitle(thumbnail));
  figure.append(caption);
  return figure;
}

function createNoThumbnailFigure(volume: Volume): HTMLElement {
  const figure = make('figure', 'card-thumbnail is-empty');
  figure.dataset.volumeId = volume.id;
  figure.dataset.testid = 'thumbnail-missing';
  const placeholder = make('span', 'thumbnail-placeholder is-empty', '馆方未提供缩略图');
  placeholder.setAttribute('role', 'img');
  placeholder.setAttribute('aria-label', '馆方未提供缩略图');
  figure.append(placeholder);
  return figure;
}

function createVolumeCard(volume: Volume): HTMLElement {
  const card = make('article', 'volume-card') as HTMLElement;
  card.dataset.volumeId = volume.id;
  card.dataset.sheetNumber = volume.sheetNumber;
  card.dataset.testid = 'volume-card';
  card.tabIndex = 0;
  card.setAttribute('aria-label', `图幅 ${volume.sheetNumber}，${volume.volumeNumber}，${volume.title}`);

  const thumbRail = make('div', 'card-thumb-rail');
  thumbRail.setAttribute('aria-label', `${volume.title}的缩略图`);
  if (volume.thumbnails.length === 0) {
    thumbRail.append(createNoThumbnailFigure(volume));
  } else {
    for (const thumbnail of volume.thumbnails) thumbRail.append(createThumbnailFigure(thumbnail, volume));
  }

  const body = make('div', 'card-body');
  const meta = make('p', 'card-meta', `图幅 ${volume.sheetNumber} · ${volume.volumeNumber}`);
  const title = make('h3', 'card-title', volume.title);
  const era = make('p', 'card-era', volume.era || '年代区间缺失');
  era.dataset.testid = 'volume-era';
  const description = make('p', 'card-description', descriptionText(volume));
  description.dataset.testid = 'volume-description';
  description.dataset.empty = volume.descriptionMissing ? 'true' : 'false';
  description.title = descriptionText(volume);
  if (volume.descriptionMissing) description.classList.add('is-empty');
  const open = make('button', 'card-open', '查看卷册') as HTMLButtonElement;
  open.type = 'button';
  open.dataset.testid = 'open-volume';
  open.addEventListener('click', (event) => {
    event.stopPropagation();
    void openVolume(volume.id);
  });
  body.append(meta, title, era, description, open);
  card.append(thumbRail, body);
  card.addEventListener('click', () => void openVolume(volume.id));
  card.addEventListener('keydown', (event) => {
    if (event.key === 'Enter' || event.key === ' ') {
      event.preventDefault();
      void openVolume(volume.id);
    }
  });
  return card;
}

function renderVolumeGrid(volumes: Volume[], emptyMessage = '没有符合条件的卷册。'): void {
  grid.replaceChildren();
  grid.setAttribute('aria-busy', 'false');
  if (volumes.length === 0) {
    const empty = make('p', 'grid-empty', emptyMessage);
    empty.dataset.testid = 'grid-empty';
    grid.append(empty);
    resultCount.textContent = '0 册';
    return;
  }
  const fragment = document.createDocumentFragment();
  for (const volume of volumes) {
    volumeCache.set(volume.id, volume);
    fragment.append(createVolumeCard(volume));
  }
  grid.append(fragment);
  resultCount.textContent = `${volumes.length} 册`;
}

async function loadCatalogIndex(): Promise<CatalogIndex> {
  if (catalogIndex) return catalogIndex;
  if (indexPromise) return indexPromise;
  indexPromise = (async () => {
    const url = new URL(bootstrap.indexFile, document.baseURI);
    const response = await fetch(url, { credentials: 'same-origin', cache: 'no-cache' });
    if (!response.ok) throw new Error(`目录索引加载失败（HTTP ${response.status}）`);
    const payload = await response.json() as CatalogIndex;
    if (!Array.isArray(payload.sheets) || !Array.isArray(payload.order)) {
      throw new Error('目录索引格式不完整');
    }
    catalogIndex = payload;
    const fragment = document.createDocumentFragment();
    for (const sheet of payload.sheets) {
      const option = document.createElement('option');
      option.value = sheet.sheetNumber;
      fragment.append(option);
    }
    searchOptions.append(fragment);
    return payload;
  })();
  try {
    return await indexPromise;
  } catch (error) {
    indexPromise = null;
    throw error;
  }
}

function findSheet(index: CatalogIndex, query: string): SheetIndexEntry | null {
  const key = normalizeSheetKey(query);
  const exact = index.sheets.find((sheet) => sheet.key === key);
  if (exact) return exact;
  const prefixMatches = index.sheets.filter((sheet) => sheet.key.startsWith(key));
  return prefixMatches.length === 1 ? prefixMatches[0] : null;
}

async function fetchSheet(sheet: SheetIndexEntry): Promise<SheetPayload> {
  const cached = sheetCache.get(sheet.key);
  if (cached) return cached;
  const url = new URL(sheet.file, document.baseURI);
  const response = await fetch(url, { credentials: 'same-origin', cache: 'force-cache' });
  if (!response.ok) throw new Error(`图幅资料加载失败（HTTP ${response.status}）`);
  const payload = await response.json() as SheetPayload;
  if (payload.sheetNumber !== sheet.sheetNumber || !Array.isArray(payload.volumes)) {
    throw new Error('图幅资料与目录索引不一致');
  }
  sheetCache.set(sheet.key, payload);
  for (const volume of payload.volumes) volumeCache.set(volume.id, volume);
  return payload;
}

async function runSearch(rawQuery = searchInput.value): Promise<void> {
  const query = rawQuery.trim();
  const sequence = ++searchSequence;
  if (!query) {
    setStatus('请输入图幅编号后再检索。');
    searchInput.focus();
    return;
  }
  setStatus(`正在检索图幅 ${query}…`, true);
  grid.setAttribute('aria-busy', 'true');
  searchButton.disabled = true;
  try {
    const index = await loadCatalogIndex();
    if (sequence !== searchSequence) return;
    const sheet = findSheet(index, query);
    if (!sheet) {
      currentVolumes = [];
      renderVolumeGrid([], `未找到图幅编号“${query}”。请核对编号或从建议列表中选择。`);
      setStatus(`未找到图幅编号 ${query}。`);
      resultsTitle.focus({ preventScroll: true });
      return;
    }
    if (sheet.key !== normalizeSheetKey(query)) {
      searchInput.value = sheet.sheetNumber;
    }
    const payload = await fetchSheet(sheet);
    if (sequence !== searchSequence) return;
    currentVolumes = payload.volumes.slice();
    renderVolumeGrid(currentVolumes);
    setStatus(`图幅 ${sheet.sheetNumber}：找到 ${currentVolumes.length} 册，可选择卷册逐幅翻看。`);
    resultsTitle.focus({ preventScroll: true });
  } catch (error) {
    if (sequence !== searchSequence) return;
    currentVolumes = [];
    renderVolumeGrid([], '检索暂时不可用，请稍后重试。');
    setStatus(error instanceof Error ? error.message : '检索失败。');
  } finally {
    if (sequence === searchSequence) {
      searchButton.disabled = false;
      grid.setAttribute('aria-busy', 'false');
      const elapsed = performance.now();
      metrics.firstSearchMs = elapsed;
      document.documentElement.dataset.searchComplete = 'true';
      window.dispatchEvent(new CustomEvent('atlas:search-complete', {
        detail: { elapsed, sheetNumber: normalizeSheetKey(searchInput.value), volumeCount: currentVolumes.length },
      }));
    }
  }
}

function findVolumeInIndex(id: string): SheetIndexEntry | null {
  if (!catalogIndex) return null;
  const orderEntry = catalogIndex.order.find((entry) => entry.id === id);
  if (!orderEntry) return null;
  const key = normalizeSheetKey(orderEntry.sheetNumber);
  return catalogIndex.sheets.find((sheet) => sheet.key === key) ?? null;
}

async function ensureVolume(id: string): Promise<Volume | null> {
  const cached = volumeCache.get(id);
  if (cached) return cached;
  await loadCatalogIndex();
  const sheet = findVolumeInIndex(id);
  if (!sheet) return null;
  const payload = await fetchSheet(sheet);
  return volumeCache.get(id) ?? payload.volumes.find((volume) => volume.id === id) ?? null;
}

function makeReaderStagePlaceholder(text: string, missing = false): HTMLElement {
  const placeholder = make('div', 'reader-stage-placeholder', text);
  placeholder.dataset.testid = missing ? 'reader-thumbnail-missing' : 'reader-thumbnail-placeholder';
  placeholder.setAttribute('role', 'img');
  placeholder.setAttribute('aria-label', text);
  return placeholder;
}

function renderReaderStage(thumbnail: Thumbnail | null): void {
  readerStage.replaceChildren();
  if (!thumbnail) {
    readerStage.dataset.missing = 'true';
    readerStage.append(makeReaderStagePlaceholder('馆方未提供缩略图'));
    readerThumbTitle.textContent = '无缩略图可翻看';
    return;
  }
  if (thumbnail.missing || !thumbnail.src) {
    readerStage.dataset.missing = 'true';
    readerStage.append(makeReaderStagePlaceholder(`缩略图缺失：${thumbnailTitle(thumbnail)}`, true));
    readerThumbTitle.textContent = `${thumbnailTitle(thumbnail)} · 缩略图缺失`;
    return;
  }
  readerStage.dataset.missing = 'false';
  const wrap = make('div', 'reader-image-wrap');
  const placeholder = make('div', 'reader-stage-placeholder', '缩略图载入中');
  placeholder.dataset.testid = 'reader-thumbnail-placeholder';
  const image = document.createElement('img');
  image.src = thumbnail.src;
  image.alt = thumbnailTitle(thumbnail);
  image.width = 960;
  image.height = 640;
  image.decoding = 'async';
  image.dataset.thumbnailId = thumbnail.id;
  const fallback = make('div', 'reader-stage-fallback', '缩略图缺失：无法加载该幅图像');
  fallback.dataset.testid = 'reader-thumbnail-error-fallback';
  fallback.hidden = true;
  image.addEventListener('load', () => {
    wrap.dataset.loaded = 'true';
  });
  image.addEventListener('error', () => {
    image.hidden = true;
    fallback.hidden = false;
    fallback.dataset.testid = 'reader-thumbnail-missing';
    wrap.dataset.failed = 'true';
  });
  wrap.append(placeholder, image, fallback);
  readerStage.append(wrap);
  readerThumbTitle.textContent = `${thumbnailTitle(thumbnail)} · 第 ${currentThumbnail + 1} 幅`;
  const preloader = new Image();
  preloader.decoding = 'async';
  preloader.src = thumbnail.src;
}

function renderThumbnailStrip(volume: Volume): void {
  readerThumbStrip.replaceChildren();
  if (volume.thumbnails.length === 0) {
    const none = make('p', 'reader-strip-empty', '本卷册没有缩略图。');
    readerThumbStrip.append(none);
    return;
  }
  volume.thumbnails.forEach((thumbnail, index) => {
    const button = make('button', 'reader-thumb-button') as HTMLButtonElement;
    button.type = 'button';
    button.dataset.thumbnailIndex = String(index);
    button.dataset.missing = thumbnail.missing ? 'true' : 'false';
    button.setAttribute('aria-label', `查看第 ${index + 1} 幅：${thumbnailTitle(thumbnail)}`);
    button.setAttribute('aria-pressed', index === currentThumbnail ? 'true' : 'false');
    const marker = make('span', 'reader-thumb-marker', thumbnail.missing ? '缺' : String(index + 1));
    const label = make('span', 'reader-thumb-label', thumbnailTitle(thumbnail));
    button.append(marker, label);
    button.addEventListener('click', () => selectThumbnail(index));
    readerThumbStrip.append(button);
  });
}

function updateReaderControls(volume: Volume): void {
  const hasThumbnails = volume.thumbnails.length > 0;
  previousThumb.disabled = !hasThumbnails || currentThumbnail <= 0;
  nextThumb.disabled = !hasThumbnails || currentThumbnail >= volume.thumbnails.length - 1;
  const order = catalogIndex?.order ?? [];
  const position = order.findIndex((entry) => entry.id === volume.id);
  previousVolume.disabled = position <= 0;
  nextVolume.disabled = position < 0 || position >= order.length - 1;
}

function selectThumbnail(index: number): void {
  if (!currentReaderVolume) return;
  const nextIndex = Math.max(0, Math.min(currentReaderVolume.thumbnails.length - 1, index));
  currentThumbnail = nextIndex;
  renderReaderStage(currentReaderVolume.thumbnails[nextIndex] ?? null);
  for (const button of readerThumbStrip.querySelectorAll<HTMLButtonElement>('button[data-thumbnail-index]')) {
    button.setAttribute('aria-pressed', button.dataset.thumbnailIndex === String(nextIndex) ? 'true' : 'false');
  }
  updateReaderControls(currentReaderVolume);
  const redrawStarted = performance.now();
  requestAnimationFrame(() => {
    const elapsed = performance.now() - redrawStarted;
    metrics.lastRedrawMs = elapsed;
    metrics.lastRedrawAt = performance.now();
    window.dispatchEvent(new CustomEvent('atlas:redraw', { detail: { elapsed, volumeId: currentReaderVolume?.id } }));
  });
}

function showReader(volume: Volume): void {
  currentReaderVolume = volume;
  currentThumbnail = 0;
  reader.dataset.open = 'true';
  reader.dataset.volumeId = volume.id;
  reader.dataset.sheetNumber = volume.sheetNumber;
  reader.hidden = false;
  readerTitle.textContent = `${volume.volumeNumber} · ${volume.title}`;
  readerMeta.textContent = `图幅 ${volume.sheetNumber} · ${volume.era || '年代区间缺失'}`;
  readerDescription.textContent = descriptionText(volume);
  readerDescription.dataset.empty = volume.descriptionMissing ? 'true' : 'false';
  renderReaderStage(volume.thumbnails[0] ?? null);
  renderThumbnailStrip(volume);
  updateReaderControls(volume);
  for (const card of grid.querySelectorAll<HTMLElement>('.volume-card')) {
    const selected = card.dataset.volumeId === volume.id;
    card.classList.toggle('is-current', selected);
    if (selected) card.setAttribute('aria-current', 'true');
    else card.removeAttribute('aria-current');
  }
  for (const thumbnail of volume.thumbnails) {
    if (!thumbnail.src) continue;
    const preloader = new Image();
    preloader.decoding = 'async';
    preloader.src = thumbnail.src;
  }
  requestAnimationFrame(() => {
    metrics.lastRedrawAt = performance.now();
    window.dispatchEvent(new CustomEvent('atlas:reader-open', { detail: { volumeId: volume.id } }));
  });
}

async function openVolume(id: string): Promise<void> {
  const sequence = ++navigationSequence;
  setStatus('正在载入卷册详情…', true);
  try {
    if (!catalogIndex) {
      try {
        await loadCatalogIndex();
      } catch {
        // Cached initial volumes can still be opened when the optional index is unavailable.
      }
    }
    const volume = await ensureVolume(id);
    if (sequence !== navigationSequence) return;
    if (!volume) {
      setStatus('未找到该卷册的公开资料。');
      return;
    }
    showReader(volume);
    setStatus(`正在查看图幅 ${volume.sheetNumber} 的 ${volume.volumeNumber}。`);
  } catch (error) {
    if (sequence !== navigationSequence) return;
    setStatus(error instanceof Error ? error.message : '卷册详情加载失败。');
  }
}

async function shiftVolume(delta: number): Promise<void> {
  if (!currentReaderVolume || !catalogIndex) return;
  const position = catalogIndex.order.findIndex((entry) => entry.id === currentReaderVolume?.id);
  const next = position < 0 ? undefined : catalogIndex.order[position + delta];
  if (!next) return;
  await openVolume(next.id);
}

function closeReader(): void {
  reader.dataset.open = 'false';
  reader.hidden = true;
  for (const card of grid.querySelectorAll<HTMLElement>('.volume-card.is-current')) {
    card.classList.remove('is-current');
    card.removeAttribute('aria-current');
  }
  currentReaderVolume = null;
}

searchForm.addEventListener('submit', (event) => {
  event.preventDefault();
  void runSearch();
});

searchInput.addEventListener('input', () => {
  document.documentElement.dataset.searchComplete = 'false';
});

readerClose.addEventListener('click', closeReader);
previousThumb.addEventListener('click', () => selectThumbnail(currentThumbnail - 1));
nextThumb.addEventListener('click', () => selectThumbnail(currentThumbnail + 1));
previousVolume.addEventListener('click', () => void shiftVolume(-1));
nextVolume.addEventListener('click', () => void shiftVolume(1));
reader.addEventListener('keydown', (event) => {
  if (event.key === 'Escape') closeReader();
});

for (const volume of bootstrap.initialVolumes) volumeCache.set(volume.id, volume);
currentVolumes = bootstrap.initialVolumes.slice();
renderVolumeGrid(currentVolumes);
setStatus(`已载入 ${currentVolumes.length} 册首页馆藏。输入图幅编号可检索全部目录。`);
metrics.initialInteractiveMs = performance.now();
window.__COLLECTION_ATLAS_READY__ = { at: performance.now(), volumeCount: currentVolumes.length };
document.documentElement.dataset.appReady = 'true';
document.documentElement.dataset.initialCards = String(currentVolumes.length);
window.dispatchEvent(new CustomEvent('atlas:ready', { detail: window.__COLLECTION_ATLAS_READY__ }));

window.__COLLECTION_ATLAS__ = {
  search: (sheetNumber: string) => runSearch(sheetNumber),
  openVolume,
  currentVolumes: () => currentVolumes.slice(),
};

void loadCatalogIndex()
  .then(() => {
    if (currentReaderVolume) updateReaderControls(currentReaderVolume);
  })
  .catch((error: unknown) => {
    setStatus(error instanceof Error ? error.message : '馆藏目录索引加载失败。');
  });
