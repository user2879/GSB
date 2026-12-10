import '../styles.css';
import corpusData from '../generated/corpus.json';
import policyData from '../generated/policy.json';
import { captureSubmission } from '../core/submission';
import { SubmissionQueue, type QueueEvent } from '../core/submission-queue';
import type {
  AnnotationEntry,
  AnnotationSource,
  CaptureResult,
  CorpusDocument,
  HostPolicy,
  SubmissionSnapshot,
  SubmissionStatus,
} from '../core/types';

const corpus = corpusData as unknown as CorpusDocument;
const policy = policyData as HostPolicy;

interface StatusRecord {
  status: SubmissionStatus;
  error?: string;
  sourceErrors?: string[];
  startedAt?: number;
  elapsedMs?: number;
  attempts: number;
}

const app = document.querySelector<HTMLDivElement>('#app');
if (!app) throw new Error('缺少页面挂载点。');

app.innerHTML = `
  <div class="app-shell">
    <header class="topbar">
      <div class="brand-block">
        <p class="eyebrow">石窟壁画修复组 · 现场协作</p>
        <h1>病害注记登记台</h1>
      </div>
      <nav class="topnav" aria-label="站点导航">
        <span class="nav-current" aria-current="page">注记编辑</span>
        <a href="/registry/">来源登记入口</a>
        <a href="/published/">公开成果页</a>
      </nav>
      <div class="ledger-metrics" aria-label="登记队列">
        <span>回执中 <output id="inflight-count">0</output>/8</span>
        <span>待提交 <output id="pending-count">0</output></span>
        <span>已登记 <output id="registered-count">0</output></span>
      </div>
    </header>

    <main class="workspace">
      <aside class="corpus-panel" aria-label="授权注记语料">
        <div class="panel-heading">
          <div>
            <p class="eyebrow">授权语料</p>
            <h2>注记索引</h2>
          </div>
          <output id="corpus-count" class="count-pill">${corpus.entries.length}</output>
        </div>
        <label class="search-field">
          <span>检索编号、洞窟或病害</span>
          <input id="note-search" type="search" placeholder="例如 GSB-MB-0007 / 起甲" autocomplete="off" />
        </label>
        <div class="filter-row" role="group" aria-label="病害筛选">
          <button type="button" class="filter-chip is-active" data-filter="全部">全部</button>
          <button type="button" class="filter-chip" data-filter="起甲">起甲</button>
          <button type="button" class="filter-chip" data-filter="空鼓">空鼓</button>
          <button type="button" class="filter-chip" data-filter="酥碱">酥碱</button>
        </div>
        <ol id="corpus-list" class="corpus-list"></ol>
      </aside>

      <section class="editor-panel" aria-label="注记编辑区">
        <div class="editor-titlebar">
          <div>
            <p class="eyebrow" id="current-type">起甲</p>
            <h2 id="current-id">GSB-MB-0001</h2>
          </div>
          <p id="current-location" class="location-label">第 01 窟 / 北壁 / 第 001 处</p>
        </div>

        <div class="annotation-grid">
          <form id="annotation-form" action="/api/registry" method="post" enctype="application/x-www-form-urlencoded" novalidate autocomplete="off">
            <fieldset class="nested-source-fieldset">
              <legend>注记正文</legend>
              <input id="annotation-id" name="annotationId" type="hidden" />
              <div class="field-grid">
                <label class="field">
                  <span>病害类别</span>
                  <select id="lesion-type" name="lesionType">
                    <option value="起甲">起甲</option>
                    <option value="空鼓">空鼓</option>
                    <option value="酥碱">酥碱</option>
                  </select>
                </label>
                <label class="field">
                  <span>资料位置</span>
                  <input id="location" name="location" type="text" readonly />
                </label>
              </div>
              <label class="field field-description">
                <span>病害描述 <small>分段与引用顺序按原始资料保留</small></span>
                <textarea id="description" name="description" rows="9" spellcheck="false"></textarea>
              </label>
            </fieldset>

            <fieldset class="nested-source-fieldset source-fieldset">
              <legend>影像来源条目 <output id="source-count" class="inline-count">0</output></legend>
              <div id="source-list" class="source-list"></div>
              <div class="source-actions">
                <button type="button" id="add-source" class="quiet-button">添加来源条目</button>
                <span id="source-policy" class="field-note">来源主机按清单精确匹配</span>
              </div>
            </fieldset>

            <input
              id="aux-owner-decoy"
              name="sourceChecklist"
              type="hidden"
              value="仅归属辅助来源表单"
              form="source-aux-form"
            />

            <div class="submit-row">
              <button type="submit" id="submit-annotation" class="primary-button">提交该条注记</button>
              <button type="button" id="bulk-submit" class="secondary-button">连续提交全部可登记注记</button>
            </div>
            <p class="keyboard-note">也可在病害描述中按 Ctrl + Enter 提交。提交时按表单归属即时抓取控件，不使用上一版输入值。</p>
          </form>

          <aside class="signature-panel" aria-label="复核签名与提交结果">
            <div class="signature-card">
              <p class="eyebrow">独立复核字段</p>
              <label class="field">
                <span>复核人签名</span>
                <input id="reviewer-signature" name="reviewerSignature" type="text" form="annotation-form" autocomplete="off" />
              </label>
              <p class="field-note">该字段位于注释区侧边，通过 <code>form</code> 关联回注记表单。</p>
            </div>

            <div id="submission-status" class="status-card" data-state="idle" role="status" aria-live="polite">
              <span class="status-kicker">提交结果</span>
              <strong id="submission-status-text">尚未提交</strong>
              <p id="submission-detail">填写后可先核对提交目标与控件快照。</p>
              <button id="retry-button" class="retry-button" type="button" hidden>按首次快照重试</button>
            </div>
          </aside>
        </div>

        <section class="snapshot-panel" aria-labelledby="snapshot-title">
          <div class="snapshot-heading">
            <div>
              <p class="eyebrow">提交前核对</p>
              <h2 id="snapshot-title">本次送出的控件与目标</h2>
            </div>
            <div class="snapshot-facts">
              <span>控件 <output id="control-count">0</output></span>
              <span>归属不符 <output id="ownership-mismatch" data-count="0">0</output></span>
            </div>
          </div>
          <div class="target-line">
            <span>实际提交目标</span>
            <code id="submission-target"></code>
          </div>
          <ul id="source-error-list" class="source-error-list" aria-live="polite"></ul>
          <div class="control-table-wrap">
            <table class="control-table">
              <thead><tr><th scope="col">控件名</th><th scope="col">随本次提交的原值</th></tr></thead>
              <tbody id="submitted-controls"></tbody>
            </table>
          </div>
        </section>

        <section class="pipeline-panel" aria-labelledby="pipeline-title">
          <div class="snapshot-heading">
            <div>
              <p class="eyebrow">连续提交</p>
              <h2 id="pipeline-title">等待回执与待提交积压</h2>
            </div>
            <p class="queue-policy">同时在途最多 8 条；其余保持待提交。</p>
          </div>
          <div class="queue-columns">
            <div><h3>等待回执</h3><p id="inflight-list" class="queue-list">无</p></div>
            <div><h3>待提交积压</h3><p id="pending-list" class="queue-list">无</p></div>
          </div>
        </section>
      </section>
    </main>

    <form id="source-aux-form" class="auxiliary-form" aria-hidden="true">
      <input name="auxiliaryChecklist" type="hidden" value="辅助来源表单留档" />
    </form>
  </div>
`;

function getElement<T extends Element>(selector: string): T {
  const element = document.querySelector<T>(selector);
  if (!element) throw new Error(`缺少页面元素：${selector}`);
  return element;
}

const form = getElement<HTMLFormElement>('#annotation-form');
const sourceList = getElement<HTMLDivElement>('#source-list');
const currentIdEl = getElement<HTMLElement>('#current-id');
const currentTypeEl = getElement<HTMLElement>('#current-type');
const currentLocationEl = getElement<HTMLElement>('#current-location');
const annotationIdInput = getElement<HTMLInputElement>('#annotation-id');
const lesionTypeInput = getElement<HTMLSelectElement>('#lesion-type');
const locationInput = getElement<HTMLInputElement>('#location');
const descriptionInput = getElement<HTMLTextAreaElement>('#description');
const signatureInput = getElement<HTMLInputElement>('#reviewer-signature');
const sourceCountEl = getElement<HTMLOutputElement>('#source-count');
const sourcePolicyEl = getElement<HTMLElement>('#source-policy');
const sourceErrorList = getElement<HTMLUListElement>('#source-error-list');
const targetEl = getElement<HTMLElement>('#submission-target');
const controlCountEl = getElement<HTMLOutputElement>('#control-count');
const mismatchEl = getElement<HTMLOutputElement>('#ownership-mismatch');
const controlsBody = getElement<HTMLTableSectionElement>('#submitted-controls');
const statusCard = getElement<HTMLElement>('#submission-status');
const statusText = getElement<HTMLElement>('#submission-status-text');
const statusDetail = getElement<HTMLElement>('#submission-detail');
const retryButton = getElement<HTMLButtonElement>('#retry-button');
const corpusList = getElement<HTMLOListElement>('#corpus-list');
const searchInput = getElement<HTMLInputElement>('#note-search');
const inflightCountEl = getElement<HTMLOutputElement>('#inflight-count');
const pendingCountEl = getElement<HTMLOutputElement>('#pending-count');
const registeredCountEl = getElement<HTMLOutputElement>('#registered-count');
const inflightListEl = getElement<HTMLElement>('#inflight-list');
const pendingListEl = getElement<HTMLElement>('#pending-list');
const bulkButton = getElement<HTMLButtonElement>('#bulk-submit');
const submitButton = getElement<HTMLButtonElement>('#submit-annotation');

form.setAttribute('action', policy.registry.endpoint);

const statusById = new Map<string, StatusRecord>();
const failedSnapshots = new Map<string, SubmissionSnapshot>();
const badgeById = new Map<string, HTMLElement>();
const itemById = new Map<string, HTMLElement>();
let selectedId = corpus.entries[0]?.annotationId ?? '';
let activeFilter = '全部';
let previewFrame = 0;

for (const entry of corpus.entries) {
  statusById.set(entry.annotationId, { status: 'idle', attempts: 0 });
}

function statusLabel(status: SubmissionStatus): string {
  switch (status) {
    case 'queued':
      return '待提交';
    case 'inflight':
      return '等待回执';
    case 'registered':
      return '已登记';
    case 'rejected':
      return '未登记';
    case 'failed':
      return '未登记';
    default:
      return '待提交';
  }
}

function statusRecord(id: string): StatusRecord {
  const existing = statusById.get(id);
  if (existing) return existing;
  const created: StatusRecord = { status: 'idle', attempts: 0 };
  statusById.set(id, created);
  return created;
}

function makeBadge(entry: AnnotationEntry): HTMLElement {
  const badge = document.createElement('span');
  badge.className = 'status-badge';
  badge.dataset.status = 'idle';
  badge.dataset.statusFor = entry.annotationId;
  badge.textContent = '待提交';
  return badge;
}

function renderCorpusList(): void {
  const fragment = document.createDocumentFragment();
  for (const entry of corpus.entries) {
    const item = document.createElement('li');
    item.className = 'corpus-item';
    item.dataset.annotationId = entry.annotationId;
    item.dataset.lesionType = entry.lesionType;
    item.dataset.search = `${entry.annotationId} ${entry.location} ${entry.lesionType} ${entry.description}`.toLowerCase();

    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'corpus-select';
    button.dataset.selectId = entry.annotationId;

    const topLine = document.createElement('span');
    topLine.className = 'corpus-topline';
    const id = document.createElement('strong');
    id.textContent = entry.annotationId;
    topLine.append(id, makeBadge(entry));

    const location = document.createElement('span');
    location.className = 'corpus-location';
    location.textContent = entry.location;

    const meta = document.createElement('span');
    meta.className = 'corpus-meta';
    meta.textContent = `${entry.lesionType} · ${entry.sources.length} 个来源 · ${entry.published ? '已公开' : '未公开'}`;

    button.append(topLine, location, meta);
    item.append(button);
    fragment.append(item);
    itemById.set(entry.annotationId, item);
    badgeById.set(entry.annotationId, topLine.querySelector<HTMLElement>('.status-badge')!);
  }
  corpusList.replaceChildren(fragment);
}

function createSourceRow(source: AnnotationSource, index: number): HTMLDivElement {
  const row = document.createElement('div');
  row.className = 'source-row';
  row.dataset.sourceIndex = String(index + 1);

  const marker = document.createElement('span');
  marker.className = 'source-marker';
  marker.textContent = String(index + 1).padStart(2, '0');

  const fields = document.createElement('div');
  fields.className = 'source-fields';

  const urlLabel = document.createElement('label');
  urlLabel.className = 'field source-url-field';
  const urlCaption = document.createElement('span');
  urlCaption.textContent = '影像来源地址';
  const urlInput = document.createElement('input');
  urlInput.type = 'text';
  urlInput.name = 'sourceUrl';
  urlInput.value = source.url;
  urlInput.spellcheck = false;
  urlInput.autocomplete = 'off';
  urlInput.inputMode = 'url';
  urlLabel.append(urlCaption, urlInput);

  const labelLabel = document.createElement('label');
  labelLabel.className = 'field source-label-field';
  const labelCaption = document.createElement('span');
  labelCaption.textContent = '来源条目说明';
  const labelInput = document.createElement('input');
  labelInput.type = 'text';
  labelInput.name = 'sourceLabel';
  labelInput.value = source.label;
  labelInput.autocomplete = 'off';
  labelLabel.append(labelCaption, labelInput);

  const remove = document.createElement('button');
  remove.type = 'button';
  remove.className = 'remove-source';
  remove.textContent = '移除';
  remove.setAttribute('aria-label', `移除第 ${index + 1} 个影像来源`);
  remove.addEventListener('click', () => {
    row.remove();
    renumberSources();
    schedulePreview();
  });

  fields.append(urlLabel, labelLabel);
  row.append(marker, fields, remove);
  return row;
}

function renumberSources(): void {
  const rows = sourceList.querySelectorAll<HTMLElement>('.source-row');
  rows.forEach((row, index) => {
    row.dataset.sourceIndex = String(index + 1);
    const marker = row.querySelector<HTMLElement>('.source-marker');
    if (marker) marker.textContent = String(index + 1).padStart(2, '0');
    const remove = row.querySelector<HTMLButtonElement>('.remove-source');
    if (remove) remove.setAttribute('aria-label', `移除第 ${index + 1} 个影像来源`);
  });
  sourceCountEl.value = String(rows.length);
  sourceCountEl.textContent = String(rows.length);
}

function renderSources(sources: AnnotationSource[]): void {
  const rows = sources.map((source, index) => createSourceRow(source, index));
  sourceList.replaceChildren(...rows);
  renumberSources();
}

function applyEntry(entry: AnnotationEntry, options: { updatePreview?: boolean; updateSelection?: boolean } = {}): void {
  selectedId = entry.annotationId;
  annotationIdInput.value = entry.annotationId;
  lesionTypeInput.value = entry.lesionType;
  locationInput.value = entry.location;
  descriptionInput.value = entry.description;
  signatureInput.value = entry.reviewerSignature;
  currentIdEl.textContent = entry.annotationId;
  currentTypeEl.textContent = `${entry.lesionType} · ${entry.published ? '公开成果可见' : '仅组内可见'}`;
  currentLocationEl.textContent = entry.location;
  renderSources(entry.sources);
  if (options.updateSelection !== false) {
    for (const [id, item] of itemById) item.classList.toggle('is-selected', id === entry.annotationId);
  }
  if (options.updatePreview !== false) schedulePreview();
  updateStatusPanel(entry.annotationId);
}

function currentEntry(): AnnotationEntry {
  return corpus.entries.find((entry) => entry.annotationId === selectedId) ?? corpus.entries[0]!;
}

function schedulePreview(): void {
  if (previewFrame) return;
  previewFrame = requestAnimationFrame(() => {
    previewFrame = 0;
    refreshPreview();
  });
}

function refreshPreview(): CaptureResult {
  const capture = captureSubmission(form, location.href, policy);
  targetEl.textContent = capture.target;
  targetEl.dataset.allowed = String(capture.targetAllowed);
  controlCountEl.value = String(capture.fieldCount);
  controlCountEl.textContent = String(capture.fieldCount);
  mismatchEl.value = String(capture.mismatchCount);
  mismatchEl.textContent = String(capture.mismatchCount);
  mismatchEl.dataset.count = String(capture.mismatchCount);

  const fragment = document.createDocumentFragment();
  for (const entry of capture.fields) {
    const row = document.createElement('tr');
    row.dataset.fieldName = entry.name;
    const name = document.createElement('td');
    name.textContent = entry.name;
    const value = document.createElement('td');
    value.textContent = entry.value;
    row.append(name, value);
    fragment.append(row);
  }
  controlsBody.replaceChildren(fragment);

  sourceErrorList.replaceChildren(
    ...capture.sourceErrors.map((error) => {
      const item = document.createElement('li');
      item.textContent = error;
      return item;
    }),
  );
  if (!capture.targetAllowed) {
    const item = document.createElement('li');
    item.textContent = capture.targetError;
    sourceErrorList.append(item);
  }
  sourcePolicyEl.textContent = capture.sourceErrors.length
    ? `${capture.sourceErrors.length} 个来源地址不被接受`
    : `来源协议与主机均通过清单校验`;
  return capture;
}

function updateBadge(id: string): void {
  const badge = badgeById.get(id);
  const record = statusRecord(id);
  if (!badge) return;
  badge.dataset.status = record.status;
  badge.textContent = statusLabel(record.status);
}

function updateQueuePanels(): void {
  inflightCountEl.value = String(queue.activeCount);
  inflightCountEl.textContent = String(queue.activeCount);
  pendingCountEl.value = String(queue.pendingCount);
  pendingCountEl.textContent = String(queue.pendingCount);
  registeredCountEl.value = String([...statusById.values()].filter((record) => record.status === 'registered').length);
  registeredCountEl.textContent = registeredCountEl.value;
  inflightListEl.textContent = queue.inFlightIds.length ? queue.inFlightIds.join(' · ') : '无';
  pendingListEl.textContent = queue.pendingIds.length ? queue.pendingIds.join(' · ') : '无';
}

function updateStatusPanel(id: string): void {
  if (id !== selectedId) return;
  const record = statusRecord(id);
  statusCard.dataset.state = record.status;
  if (record.status === 'queued') {
    statusText.textContent = '待提交';
    statusDetail.textContent = '该条注记已进入待提交队列，登记入口尚未收到回执。';
    retryButton.hidden = true;
  } else if (record.status === 'inflight') {
    statusText.textContent = '等待登记回执…';
    statusDetail.textContent = '提交快照已送出，正在等待来源登记入口确认。';
    retryButton.hidden = true;
  } else if (record.status === 'registered') {
    statusText.textContent = '已登记';
    statusDetail.textContent = record.elapsedMs === undefined
      ? '来源登记入口已接收该条注记。'
      : `来源登记入口已接收该条注记，显示耗时 ${record.elapsedMs.toFixed(1)} ms。`;
    retryButton.hidden = true;
  } else if (record.status === 'rejected') {
    statusText.textContent = '未登记 · 来源地址不被接受';
    const reason = (record.sourceErrors ?? []).join('；') || record.error || '该条注记未发送。';
    statusDetail.textContent = `来源地址不被接受：${reason} 正文与签名仍保留在编辑区，不会随该次提交丢弃。`;
    retryButton.hidden = true;
  } else if (record.status === 'failed') {
    statusText.textContent = '未登记 · 回执失败';
    statusDetail.textContent = `${record.error ?? '登记入口连接中断'}。可按首次提交快照重试。`;
    retryButton.hidden = false;
  } else {
    statusText.textContent = '尚未提交';
    statusDetail.textContent = '填写后可先核对提交目标与控件快照。';
    retryButton.hidden = true;
  }
}

function setRecordStatus(id: string, status: SubmissionStatus, patch: Partial<StatusRecord> = {}): void {
  const record = statusRecord(id);
  Object.assign(record, patch, { status });
  updateBadge(id);
  updateQueuePanels();
  if (id === selectedId) updateStatusPanel(id);
}

const queue = new SubmissionQueue({
  maxConcurrent: 8,
  onEvent: (event: QueueEvent) => {
    if (event.phase === 'queued') {
      setRecordStatus(event.snapshot.annotationId, 'queued', { error: undefined, sourceErrors: undefined, elapsedMs: undefined });
    } else if (event.phase === 'inflight') {
      setRecordStatus(event.snapshot.annotationId, 'inflight');
      updateQueuePanels();
    } else if (event.phase === 'registered') {
      const record = statusRecord(event.snapshot.annotationId);
      const elapsedMs = record.startedAt === undefined ? undefined : performance.now() - record.startedAt;
      setRecordStatus(event.snapshot.annotationId, 'registered', {
        elapsedMs,
        attempts: record.attempts + 1,
        error: undefined,
        sourceErrors: undefined,
      });
      failedSnapshots.delete(event.snapshot.annotationId);
      updateQueuePanels();
    } else if (event.phase === 'failed') {
      const record = statusRecord(event.snapshot.annotationId);
      failedSnapshots.set(event.snapshot.annotationId, event.snapshot);
      setRecordStatus(event.snapshot.annotationId, 'failed', {
        error: event.error,
        attempts: record.attempts + 1,
      });
      updateQueuePanels();
    }
  },
});

function submitCapture(capture: CaptureResult, source: 'form' | 'snapshot' = 'form'): boolean {
  const id = annotationIdInput.value;
  if (!capture.targetAllowed) {
    setRecordStatus(id, 'rejected', {
      error: capture.targetError,
      sourceErrors: [capture.targetError],
      startedAt: undefined,
    });
    return false;
  }
  if (capture.sourceErrors.length > 0) {
    setRecordStatus(id, 'rejected', {
      error: '来源地址不被接受',
      sourceErrors: capture.sourceErrors,
      startedAt: undefined,
    });
    return false;
  }
  if (!capture.snapshot) {
    setRecordStatus(id, 'rejected', {
      error: '注记编号缺失，未发送。',
      sourceErrors: ['注记编号缺失。'],
      startedAt: undefined,
    });
    return false;
  }

  const existing = statusRecord(id);
  if (existing.status === 'queued' || existing.status === 'inflight' || existing.status === 'registered') {
    return false;
  }
  const startedAt = performance.now();
  setRecordStatus(id, 'queued', {
    startedAt,
    error: undefined,
    sourceErrors: undefined,
    elapsedMs: undefined,
  });
  const accepted = queue.enqueue(capture.snapshot);
  if (!accepted) setRecordStatus(id, source === 'snapshot' ? 'failed' : existing.status, existing);
  return accepted;
}

function submitCurrent(): void {
  const capture = refreshPreview();
  submitCapture(capture);
}

function handleQueueBulk(): void {
  const previousSelection = selectedId;
  bulkButton.disabled = true;
  bulkButton.textContent = '正在建立待提交快照…';

  try {
    for (const entry of corpus.entries) {
      const record = statusRecord(entry.annotationId);
      if (record.status === 'registered' || record.status === 'queued' || record.status === 'inflight' || record.status === 'failed') continue;
      applyEntry(entry, { updatePreview: false, updateSelection: false });
      const capture = captureSubmission(form, location.href, policy);
      submitCapture(capture);
    }
    const previous = corpus.entries.find((entry) => entry.annotationId === previousSelection);
    if (previous) applyEntry(previous);
    refreshPreview();
    updateQueuePanels();
  } finally {
    bulkButton.disabled = false;
    bulkButton.textContent = '连续提交全部可登记注记';
  }
}

function retryCurrent(): void {
  const snapshot = failedSnapshots.get(selectedId);
  if (!snapshot) return;
  const record = statusRecord(selectedId);
  setRecordStatus(selectedId, 'queued', {
    startedAt: performance.now(),
    error: undefined,
    sourceErrors: undefined,
    elapsedMs: undefined,
    attempts: record.attempts,
  });
  queue.enqueue(snapshot);
}

function matchesFilter(entry: AnnotationEntry): boolean {
  const search = searchInput.value.trim().toLowerCase();
  const matchesType = activeFilter === '全部' || entry.lesionType === activeFilter;
  if (!matchesType) return false;
  if (!search) return true;
  return `${entry.annotationId} ${entry.location} ${entry.lesionType} ${entry.description}`.toLowerCase().includes(search);
}

function applyVisibility(): void {
  for (const entry of corpus.entries) {
    const item = itemById.get(entry.annotationId);
    if (item) item.hidden = !matchesFilter(entry);
  }
}

corpusList.addEventListener('click', (event) => {
  const target = event.target instanceof Element ? event.target.closest<HTMLElement>('[data-select-id]') : null;
  const id = target?.dataset.selectId;
  if (!id) return;
  const entry = corpus.entries.find((candidate) => candidate.annotationId === id);
  if (entry) applyEntry(entry);
});

searchInput.addEventListener('input', applyVisibility);

document.querySelectorAll<HTMLButtonElement>('[data-filter]').forEach((button) => {
  button.addEventListener('click', () => {
    activeFilter = button.dataset.filter ?? '全部';
    document.querySelectorAll<HTMLButtonElement>('[data-filter]').forEach((candidate) => {
      candidate.classList.toggle('is-active', candidate === button);
    });
    applyVisibility();
  });
});

document.addEventListener('input', () => schedulePreview());
document.addEventListener('change', () => schedulePreview());

getElement<HTMLButtonElement>('#add-source').addEventListener('click', () => {
  const row = createSourceRow({ url: '', label: '' }, sourceList.querySelectorAll('.source-row').length);
  sourceList.append(row);
  renumberSources();
  row.querySelector<HTMLInputElement>('input[name="sourceUrl"]')?.focus();
  schedulePreview();
});

form.addEventListener('submit', (event) => {
  event.preventDefault();
  submitCurrent();
});

descriptionInput.addEventListener('keydown', (event) => {
  if ((event.ctrlKey || event.metaKey) && event.key === 'Enter') {
    event.preventDefault();
    submitCurrent();
  }
});

retryButton.addEventListener('click', retryCurrent);
bulkButton.addEventListener('click', handleQueueBulk);

renderCorpusList();
applyEntry(corpus.entries[0]!, { updatePreview: false });
refreshPreview();
updateQueuePanels();

window.__annotationRegistry = {
  corpusCount: corpus.entries.length,
  select: (id: string) => {
    const entry = corpus.entries.find((candidate) => candidate.annotationId === id);
    if (entry) applyEntry(entry);
  },
  capture: () => refreshPreview(),
  statuses: () => Object.fromEntries([...statusById.entries()].map(([id, record]) => [id, { ...record }])),
  queue: () => ({ inflight: queue.inFlightIds, pending: queue.pendingIds, maxConcurrent: queue.maxConcurrent }),
};

declare global {
  interface Window {
    __annotationRegistry: {
      corpusCount: number;
      select: (id: string) => void;
      capture: () => CaptureResult;
      statuses: () => Record<string, StatusRecord>;
      queue: () => { inflight: string[]; pending: string[]; maxConcurrent: number };
    };
    __muralUnsafe?: boolean;
    __sourceOpened?: number;
  }
}
