import './styles.css';
import shortScore from '../data/score-short.txt?raw';
import defaultProgressJson from '../data/progress.json';
import { IncrementalPhraseParser, parsePhrases } from './parser';
import { initialProgress, normalizeProgress, resolveProgress } from './progress';
import type {
  Phrase,
  ProgressPosition,
  ProgressResolution,
  StatusSnapshot,
} from './types';

const appRoot = document.querySelector<HTMLElement>('#app');
if (!appRoot) throw new Error('缺少 #app 根节点');
const app: HTMLElement = appRoot;

app.innerHTML = `
  <div class="app-frame">
    <header class="topbar">
      <div class="brand-block">
        <span class="brand-mark" aria-hidden="true">M</span>
        <div>
          <p class="eyebrow">中级班合奏课</p>
          <h1>学生练习页</h1>
        </div>
      </div>
      <div class="top-meta">
        <span class="live-dot" aria-hidden="true"></span>
        <span id="phase-label" data-testid="phase-label">就绪</span>
      </div>
    </header>

    <section class="source-card" aria-labelledby="source-heading">
      <div class="source-copy">
        <div class="source-heading-row">
          <h2 id="source-heading">粘贴乐谱文本</h2>
          <span class="source-hint">多声部、跨行连音、空行均可</span>
        </div>
        <label class="sr-only" for="score-input">短谱长文本输入区</label>
        <textarea id="score-input" data-testid="score-input" spellcheck="false"
          placeholder="在这里粘贴谱面编辑器复制出的短谱…"></textarea>
      </div>
      <div class="source-actions">
        <button type="button" class="button button-primary" data-testid="parse-input" id="parse-input">解析输入区</button>
        <label class="button button-quiet file-button">
          打开本地文本
          <input id="score-file" data-testid="score-file" type="file" accept=".txt,.json,text/plain,application/json" />
        </label>
        <div class="sample-actions" aria-label="本地回归语料">
          <button type="button" class="text-button" data-testid="load-short-sample" id="load-short-sample">载入 1 KiB 短谱</button>
          <button type="button" class="text-button" data-testid="load-long-sample" id="load-long-sample">载入 400 KiB 合奏谱</button>
        </div>
      </div>
    </section>

    <section class="paste-status" data-testid="paste-status" data-phase="idle" aria-live="polite" aria-atomic="true">
      <div class="status-symbol" aria-hidden="true"><span class="status-pulse"></span></div>
      <div class="status-copy">
        <strong id="status-line" data-testid="status-text">练习页已就绪</strong>
        <span id="status-detail" data-testid="status-detail">已载入短谱 · 可继续粘贴</span>
      </div>
      <div class="status-progress" aria-hidden="true"><span id="status-progress-bar"></span></div>
      <span id="status-count" data-testid="status-count" class="status-count">3 句</span>
    </section>

    <main class="workspace">
      <section class="phrase-panel" aria-labelledby="phrase-heading">
        <div class="panel-heading">
          <div>
            <p class="eyebrow">乐句视图</p>
            <h2 id="phrase-heading">逐句练习</h2>
          </div>
          <span id="rendered-count" data-testid="rendered-count" class="count-pill">0 / 0</span>
        </div>
        <div id="phrase-list" data-testid="phrase-list" class="phrase-list" tabindex="0" aria-label="乐句列表"></div>
      </section>

      <aside class="practice-panel" aria-labelledby="practice-heading">
        <div class="practice-topline">
          <div>
            <p class="eyebrow">当前进度</p>
            <h2 id="practice-heading">保持正在练的那一句</h2>
          </div>
          <span id="playback-state" data-testid="playback-state" class="playback-state">待播放</span>
        </div>

        <div class="now-card">
          <p id="current-title" data-testid="current-phrase-title" class="current-title">尚未载入乐句</p>
          <div id="progress-marker" data-testid="progress-marker" class="progress-marker"
            data-phrase-id="" data-measure="" data-state="initial">
            <span class="marker-dot" aria-hidden="true"></span>
            <span id="progress-marker-text">进度待定位</span>
          </div>
          <div class="measure-step-row">
            <button type="button" class="round-button" data-testid="prev-measure" id="prev-measure" aria-label="上一小节">−</button>
            <span id="measure-label" data-testid="current-measure" class="current-measure">第 1 小节</span>
            <button type="button" class="round-button" data-testid="next-measure" id="next-measure" aria-label="下一小节">+</button>
          </div>
        </div>

        <div id="progress-warning" data-testid="progress-warning" class="progress-warning" role="alert" hidden></div>

        <div class="transport-controls">
          <button type="button" class="button button-primary play-button" data-testid="play-toggle" id="play-toggle" aria-pressed="false">
            <span id="play-icon" aria-hidden="true">▶</span>
            <span id="play-label">播放</span>
          </button>
          <button type="button" class="button button-quiet" data-testid="prev-phrase" id="prev-phrase">上一句</button>
          <button type="button" class="button button-quiet" data-testid="next-phrase" id="next-phrase">下一句</button>
        </div>

        <p class="progress-note">进度按乐句标识绑定；粘贴后不会回到开头。</p>
      </aside>
    </main>
  </div>
`;

function required<T extends Element>(selector: string): T {
  const element = document.querySelector<T>(selector);
  if (!element) throw new Error(`缺少元素 ${selector}`);
  return element;
}

const scoreInput = required<HTMLTextAreaElement>('#score-input');
const parseInputButton = required<HTMLButtonElement>('#parse-input');
const fileInput = required<HTMLInputElement>('#score-file');
const shortSampleButton = required<HTMLButtonElement>('#load-short-sample');
const longSampleButton = required<HTMLButtonElement>('#load-long-sample');
const phraseList = required<HTMLElement>('#phrase-list');
const phaseLabel = required<HTMLElement>('#phase-label');
const renderedCount = required<HTMLElement>('#rendered-count');
const statusPanel = required<HTMLElement>('.paste-status');
const statusLine = required<HTMLElement>('#status-line');
const statusDetail = required<HTMLElement>('#status-detail');
const statusCount = required<HTMLElement>('#status-count');
const statusProgressBar = required<HTMLElement>('#status-progress-bar');
const currentTitle = required<HTMLElement>('#current-title');
const progressMarker = required<HTMLElement>('#progress-marker');
const progressMarkerText = required<HTMLElement>('#progress-marker-text');
const measureLabel = required<HTMLElement>('#measure-label');
const progressWarning = required<HTMLElement>('#progress-warning');
const playToggle = required<HTMLButtonElement>('#play-toggle');
const playLabel = required<HTMLElement>('#play-label');
const playIcon = required<HTMLElement>('#play-icon');
const playbackState = required<HTMLElement>('#playback-state');
const nextPhraseButton = required<HTMLButtonElement>('#next-phrase');
const prevPhraseButton = required<HTMLButtonElement>('#prev-phrase');
const nextMeasureButton = required<HTMLButtonElement>('#next-measure');
const prevMeasureButton = required<HTMLButtonElement>('#prev-measure');

const metrics: Window['__practiceMetrics'] = {
  acceptedAt: 0,
  firstPhraseMs: null,
  completeMs: null,
  maxVisibleGapMs: 0,
  lastVisibleChangeAt: 0,
  parsedPhrases: 0,
  renderedPhrases: 0,
  interactiveMs: null,
  interactionSamples: [],
  firstPhraseSelector: null,
  errors: [],
};
window.__practiceMetrics = metrics;

let phrases: Phrase[] = [];
let activePhraseId: string | null = null;
let activeMeasure = 1;
let activeCardElement: HTMLElement | null = null;
let progressAnchor: { phraseId: string; measure: number; title: string } | null = null;
let statusSnapshot: StatusSnapshot = {
  phase: 'idle',
  text: '练习页已就绪',
  bytes: 0,
  parsed: 0,
  rendered: 0,
  total: null,
  firstPhraseMs: null,
  completeMs: null,
};
let currentSourceBytes = new TextEncoder().encode(shortScore).byteLength;
let isPlaying = false;
let playbackTimer: number | null = null;
let sessionToken = 0;
let lastSession: IngestSession | null = null;
let suppressInput = false;
let lastProgress: ProgressPosition | null = null;
let pendingMissingProgress: ProgressPosition | null = null;

interface IngestSession {
  token: number;
  start: number;
  bytes: number;
  parser: IncrementalPhraseParser;
  firstPhraseMs: number | null;
  parsed: number;
  rendered: number;
  lastVisibleAt: number;
  snapshot: ProgressPosition | null;
  pulse: number | null;
  frame: number | null;
  firstCardInserted: boolean;
  complete: boolean;
}

function formatBytes(bytes: number): string {
  if (bytes >= 1024 * 1024) return `${(bytes / 1024 / 1024).toFixed(2)} MiB`;
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} KiB`;
  return `${bytes} B`;
}

function formatMeasure(measure: number): string {
  return `第 ${measure} 小节`;
}

function formatBoundaryMarker(kind: 'start' | 'end', marker: string): string {
  const value = marker.trim();
  const alreadyLabeled = kind === 'start'
    ? /^(?:起|开始|start)(?:[·:：\s]|$)/iu.test(value)
    : /^(?:止|结束|end)(?:[·:：\s]|$)/iu.test(value);
  if (alreadyLabeled) return value;
  return `${kind === 'start' ? '起' : '止'} · ${value}`;
}

function formatMeasureRange(phrase: Phrase): string {
  if (phrase.startMeasure === phrase.endMeasure) return formatMeasure(phrase.startMeasure);
  return `第 ${phrase.startMeasure}–${phrase.endMeasure} 小节`;
}

function markVisibleChange(): void {
  const now = performance.now();
  if (lastSession && !lastSession.complete) {
    if (metrics.lastVisibleChangeAt > 0) {
      metrics.maxVisibleGapMs = Math.max(metrics.maxVisibleGapMs, now - metrics.lastVisibleChangeAt);
    }
    metrics.lastVisibleChangeAt = now;
    lastSession.lastVisibleAt = now;
  }
}

function setPhase(phase: StatusSnapshot['phase'], label: string): void {
  statusPanel.dataset.phase = phase;
  phaseLabel.textContent = label;
  document.documentElement.dataset.phase = phase;
}

function setStatus(
  phase: StatusSnapshot['phase'],
  text: string,
  detail: string,
  count?: string,
  fill?: number,
): void {
  statusSnapshot = {
    ...statusSnapshot,
    phase,
    text,
    parsed: metrics.parsedPhrases,
    rendered: metrics.renderedPhrases,
    firstPhraseMs: metrics.firstPhraseMs,
    completeMs: metrics.completeMs,
  };
  statusLine.textContent = text;
  statusDetail.textContent = detail;
  if (count !== undefined) statusCount.textContent = count;
  if (fill !== undefined) statusProgressBar.style.width = `${Math.max(4, Math.min(100, fill * 100))}%`;
  setPhase(phase, phase === 'complete' ? '完成' : phase === 'error' ? '需处理' : phase === 'idle' ? '就绪' : '处理中');
  markVisibleChange();
}

function phraseById(id: string | null): Phrase | null {
  if (!id) return null;
  return phrases.find((phrase) => phrase.id === id) ?? null;
}

function uniqueMeasureNumbers(phrase: Phrase): number[] {
  return [...new Set(phrase.measures.map((measure) => measure.number))].sort((a, b) => a - b);
}

function nearestMeasure(phrase: Phrase, desired: number): number {
  const numbers = uniqueMeasureNumbers(phrase);
  if (numbers.length === 0) return desired;
  if (numbers.includes(desired)) return desired;
  let best = numbers[0];
  let distance = Math.abs(best - desired);
  for (const number of numbers) {
    const currentDistance = Math.abs(number - desired);
    if (currentDistance < distance) {
      best = number;
      distance = currentDistance;
    }
  }
  return best;
}

function setProgress(phrase: Phrase, measure: number, options: { user?: boolean; updateSnapshot?: boolean } = {}): void {
  progressAnchor = null;
  activePhraseId = phrase.id;
  activeMeasure = measure;
  lastProgress = { phraseId: phrase.id, measure, title: phrase.title };
  pendingMissingProgress = null;
  progressWarning.hidden = true;
  progressWarning.textContent = '';
  if (options.updateSnapshot !== false && lastSession && !lastSession.complete) {
    lastSession.snapshot = { ...lastProgress };
  }
  if (options.user) {
    recordInteraction('select-progress');
    setStatus(
      lastSession && !lastSession.complete ? 'rendering' : 'complete',
      '练习位置已切换',
      `${phrase.headline} · ${formatMeasure(measure)}`,
      `${phrases.length} 句`,
    );
  }
  updateProgressPanel();
  updateActiveCards();
}

function renderProgressPanel(): void {
  if (progressAnchor && lastSession && !lastSession.complete) {
    currentTitle.textContent = progressAnchor.title;
    progressMarker.dataset.phraseId = progressAnchor.phraseId;
    progressMarker.dataset.measure = String(progressAnchor.measure);
    progressMarker.dataset.state = 'locked';
    progressMarkerText.textContent = `处理中保持 · ${formatMeasure(progressAnchor.measure)}`;
    measureLabel.textContent = formatMeasure(progressAnchor.measure);
    return;
  }
  const phrase = phraseById(activePhraseId);
  if (!phrase) {
    currentTitle.textContent = '原练习乐句暂未找到';
    progressMarker.dataset.phraseId = pendingMissingProgress?.phraseId ?? '';
    progressMarker.dataset.measure = String(pendingMissingProgress?.measure ?? '');
    progressMarker.dataset.state = 'missing';
    progressMarkerText.textContent = pendingMissingProgress
      ? `原进度 ${pendingMissingProgress.phraseId} · ${formatMeasure(pendingMissingProgress.measure)}`
      : '进度待定位';
    measureLabel.textContent = pendingMissingProgress
      ? formatMeasure(pendingMissingProgress.measure)
      : '—';
    return;
  }

  currentTitle.textContent = phrase.headline;
  progressMarker.dataset.phraseId = phrase.id;
  progressMarker.dataset.measure = String(activeMeasure);
  progressMarker.dataset.state = 'active';
  progressMarkerText.textContent = `正在练 · ${formatMeasure(activeMeasure)}`;
  measureLabel.textContent = formatMeasure(activeMeasure);
}

function updateProgressPanel(): void {
  renderProgressPanel();
}

function setCardActive(card: HTMLElement, active: boolean): void {
  card.classList.toggle('is-active', active);
  card.classList.toggle('active', active);
  card.toggleAttribute('data-active', active);
  card.setAttribute('aria-current', active ? 'true' : 'false');
  const localMarker = card.querySelector<HTMLElement>('[data-testid="phrase-progress-marker"]');
  if (!localMarker) return;
  localMarker.hidden = !active;
  if (active) localMarker.textContent = `练习进度 · ${formatMeasure(activeMeasure)}`;
}

function cardForPhrase(phraseId: string | null): HTMLElement | null {
  if (!phraseId) return null;
  if (activeCardElement?.isConnected && activeCardElement.dataset.phraseId === phraseId) {
    return activeCardElement;
  }
  const phrase = phraseById(phraseId);
  const candidate = phrase ? phraseList.children[phrase.index] : null;
  if (candidate instanceof HTMLElement && candidate.dataset.phraseId === phraseId) {
    return candidate;
  }
  return null;
}

function updateActiveCards(): void {
  const nextCard = cardForPhrase(activePhraseId);
  if (activeCardElement && activeCardElement !== nextCard) {
    setCardActive(activeCardElement, false);
  }
  if (nextCard) setCardActive(nextCard, true);
  activeCardElement = nextCard;
}

function escapeHtml(value: string): string {
  return value.replace(/[&<>"']/gu, (character) => {
    switch (character) {
      case '&': return '&amp;';
      case '<': return '&lt;';
      case '>': return '&gt;';
      case '"': return '&quot;';
      case "'": return '&#39;';
      default: return character;
    }
  });
}

function createPhraseCardHtml(phrase: Phrase): string {
  const active = phrase.id === activePhraseId;
  const activeText = `练习进度 · ${formatMeasure(activeMeasure)}`;
  const voiceLines = phrase.voices.length > 0
    ? phrase.voices.slice(0, 6)
    : [phrase.text.split(/\r?\n/u)[0] ?? ''];
  const voicesHtml = voiceLines
    .map((voice) => `<p class="voice-line">${escapeHtml(voice)}</p>`)
    .join('');
  const measures = uniqueMeasureNumbers(phrase).slice(0, 64);
  const chipsHtml = measures.map((number) => (
    `<button type="button" class="measure-chip" data-measure="${number}" ` +
    `data-testid="measure-${number}" data-measure-number="${number}" ` +
    `aria-label="练习第 ${number} 小节">${number}</button>`
  )).join('');
  const localMarker = active
    ? `<div data-testid="phrase-progress-marker" class="card-progress-marker">${escapeHtml(activeText)}</div>`
    : '<div data-testid="phrase-progress-marker" class="card-progress-marker" hidden></div>';
  const classes = `phrase phrase-card${active ? ' is-active active' : ''}`;
  const title = escapeHtml(phrase.title);
  const range = escapeHtml(formatMeasureRange(phrase));
  const startMarker = escapeHtml(formatBoundaryMarker('start', phrase.startMarker));
  const endMarker = escapeHtml(formatBoundaryMarker('end', phrase.endMarker));
  const phraseId = escapeHtml(phrase.id);
  const ariaLabel = escapeHtml(`${phrase.headline}，${formatMeasureRange(phrase)}`);

  return (
    `<article class="${classes}" data-testid="phrase-item" data-phrase-id="${phraseId}" ` +
    `data-index="${phrase.index}" data-start-measure="${phrase.startMeasure}" ` +
    `data-end-measure="${phrase.endMeasure}" data-start-marker="${escapeHtml(phrase.startMarker)}" ` +
    `data-end-marker="${escapeHtml(phrase.endMarker)}" data-title="${title}" ` +
    `role="group" aria-label="${ariaLabel}" aria-current="${active ? 'true' : 'false'}"${active ? ' data-active="true"' : ''}>` +
    `<header class="phrase-card-head"><div class="phrase-title-block">` +
    `<span class="phrase-ordinal">${escapeHtml(phrase.ordinalLabel)}</span>` +
    `<h3 data-testid="phrase-title" class="phrase-title">${title}</h3></div>` +
    `<span data-testid="measure-number" class="measure-range">${range}</span></header>` +
    `<div class="phrase-markers">` +
    `<span data-testid="phrase-start" class="marker-chip marker-start">${startMarker}</span>` +
    `<span data-testid="phrase-end" class="marker-chip marker-end">${endMarker}</span></div>` +
    `<div class="voice-preview">${voicesHtml}</div>` +
    `<div class="phrase-card-foot"><div class="measure-chips" aria-label="小节序号">${chipsHtml}</div>` +
    `<button type="button" class="phrase-select" data-testid="select-phrase" data-phrase-id="${phraseId}">练这一句</button></div>` +
    `<details class="source-details"><summary>原始多声部文本</summary>` +
    `<pre class="phrase-source">${escapeHtml(phrase.text)}</pre></details>` +
    localMarker +
    '</article>'
  );
}

function appendPhrases(batch: Phrase[]): void {
  if (batch.length === 0) return;
  const html = batch.map(createPhraseCardHtml).join('');
  const skeleton = phraseList.querySelector('[data-testid="phrase-skeleton"]');
  if (skeleton) skeleton.remove();
  phraseList.insertAdjacentHTML('beforeend', html);
  metrics.renderedPhrases = phrases.length;
  renderedCount.textContent = `${phrases.length} / ${phrases.length}`;
}

function clearPhraseListWithSkeleton(bytes: number): void {
  const skeleton = document.createElement('div');
  skeleton.dataset.testid = 'phrase-skeleton';
  skeleton.className = 'phrase-skeleton';
  skeleton.innerHTML = `
    <span class="skeleton-line skeleton-line-short"></span>
    <span class="skeleton-line"></span>
    <span class="skeleton-line skeleton-line-mid"></span>
    <span class="skeleton-note">正在提取首句 · ${formatBytes(bytes)}</span>
  `;
  phraseList.replaceChildren(skeleton);
  activeCardElement = null;
  phraseList.scrollTop = 0;
  metrics.renderedPhrases = 0;
  renderedCount.textContent = '0 / …';
}

function startPulse(session: IngestSession): void {
  const tick = (): void => {
    if (session.token !== sessionToken || session.complete) return;
    const elapsed = Math.max(0, performance.now() - session.start);
    const ratio = session.parser.progress;
    statusDetail.textContent = `已收到 ${formatBytes(session.bytes)} · 首句优先呈现 · ${Math.round(elapsed)} ms`;
    statusCount.textContent = `${session.rendered} 句`;
    statusProgressBar.style.width = `${Math.max(6, Math.min(96, ratio * 100))}%`;
    markVisibleChange();
  };
  session.pulse = window.setInterval(tick, 70);
  tick();
}

function stopPulse(session: IngestSession): void {
  if (session.pulse !== null) {
    window.clearInterval(session.pulse);
    session.pulse = null;
  }
}

function schedulePump(session: IngestSession): void {
  if (session.token !== sessionToken || session.complete) return;
  if (session.frame !== null) return;
  session.frame = window.requestAnimationFrame(() => {
    session.frame = null;
    pump(session);
  });
}

function pump(session: IngestSession): void {
  if (session.token !== sessionToken || session.complete) return;
  const frameStart = performance.now();
  const batch: Phrase[] = [];
  let parserExhausted = false;

  try {
    while (performance.now() - frameStart < 7) {
      const phrase = session.parser.next();
      if (!phrase) {
        parserExhausted = true;
        break;
      }
      session.parsed += 1;
      metrics.parsedPhrases = session.parsed;
      phrases.push(phrase);
      batch.push(phrase);
      if (batch.length >= 192) break;
    }
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error);
    metrics.errors.push(message);
    stopPulse(session);
    session.complete = true;
    setStatus('error', '解析失败', message, '0 句', 1);
    window.dispatchEvent(new CustomEvent('practice:error', { detail: { message } }));
    return;
  }

  appendPhrases(batch);
  session.rendered = phrases.length;

  if (session.firstPhraseMs === null && session.parsed > 0) {
    session.firstPhraseMs = performance.now() - session.start;
    metrics.firstPhraseMs = session.firstPhraseMs;
    metrics.acceptedAt = session.start;
    metrics.firstPhraseSelector = '[data-testid="phrase-item"] [data-testid="phrase-title"] + *';
    app.dataset.firstPhraseMs = session.firstPhraseMs.toFixed(1);
    window.dispatchEvent(new CustomEvent('practice:first-phrase', {
      detail: {
        ms: session.firstPhraseMs,
        phraseId: phrases[0]?.id,
        rendered: phrases.length,
      },
    }));
    statusPanel.dataset.firstPhraseMs = session.firstPhraseMs.toFixed(1);
  }

  statusSnapshot = {
    ...statusSnapshot,
    phase: parserExhausted ? 'complete' : 'rendering',
    text: parserExhausted ? '粘贴已解析完成' : '正在生成乐句列表',
    bytes: session.bytes,
    parsed: session.parsed,
    rendered: session.rendered,
    total: parserExhausted ? session.parsed : null,
    firstPhraseMs: metrics.firstPhraseMs,
  };
  statusDetail.textContent = parserExhausted
    ? `共 ${session.parsed} 句 · 首句 ${Math.round(session.firstPhraseMs ?? 0)} ms`
    : `已呈现 ${session.rendered} 句 · 继续解析中`;
  statusCount.textContent = `${session.rendered} 句`;
  statusProgressBar.style.width = `${parserExhausted ? 100 : Math.max(8, session.parser.progress * 100)}%`;
  renderedCount.textContent = `${phrases.length} / ${parserExhausted ? phrases.length : '…'}`;
  markVisibleChange();

  if (parserExhausted) {
    finishIngest(session);
    return;
  }

  schedulePump(session);
}

function finishIngest(session: IngestSession): void {
  if (session.complete) return;
  // A final parser call distinguishes "batch boundary" from true exhaustion.
  let trailing: Phrase | null = null;
  try {
    trailing = session.parser.next();
  } catch (error) {
    metrics.errors.push(error instanceof Error ? error.message : String(error));
  }
  if (trailing) {
    session.parsed += 1;
    phrases.push(trailing);
    appendPhrases([trailing]);
  } else {
    const finalCheck = session.parser.next();
    if (finalCheck) {
      session.parsed += 1;
      phrases.push(finalCheck);
      appendPhrases([finalCheck]);
    }
  }

  session.complete = true;
  session.rendered = phrases.length;
  metrics.parsedPhrases = phrases.length;
  metrics.renderedPhrases = phrases.length;
  metrics.completeMs = performance.now() - session.start;
  stopPulse(session);
  app.dataset.completeMs = metrics.completeMs.toFixed(1);
  statusPanel.dataset.completeMs = metrics.completeMs.toFixed(1);

  if (phrases.length === 0) {
    setStatus('error', '没有识别到乐句', '空行不会产生乐句；请检查文本中是否包含小节或乐句标记。', '0 句', 1);
    window.dispatchEvent(new CustomEvent('practice:complete', { detail: { phrases: 0, ms: metrics.completeMs } }));
    return;
  }

  const snapshot = session.snapshot ?? session.parser.embeddedProgress;
  let completionDetail = `共 ${phrases.length} 句 · 首句 ${Math.round(metrics.firstPhraseMs ?? 0)} ms · 全部 ${Math.round(metrics.completeMs)} ms`;
  if (snapshot) {
    const resolution = resolveProgress(snapshot, phrases);
    if (resolution.state === 'restored') {
      progressAnchor = null;
      activePhraseId = resolution.phrase.id;
      activeMeasure = resolution.measure;
      lastProgress = { ...snapshot };
      pendingMissingProgress = null;
      progressWarning.hidden = true;
      completionDetail += ` · 进度已保持 ${resolution.phrase.ordinalLabel} ${formatMeasure(activeMeasure)}`;
      window.dispatchEvent(new CustomEvent('practice:progress-restored', {
        detail: { phraseId: activePhraseId, measure: activeMeasure },
      }));
    } else {
      progressAnchor = null;
      pendingMissingProgress = { ...snapshot };
      lastProgress = { ...snapshot };
      activePhraseId = null;
      activeMeasure = snapshot.measure;
      progressWarning.hidden = false;
      progressWarning.textContent = `原练习进度“${snapshot.phraseId} · ${formatMeasure(snapshot.measure)}”在本次粘贴内容中不存在，已保留原记录且未自动改写；请重新选择要练的乐句。`;
      progressWarning.dataset.previousPhraseId = snapshot.phraseId;
      progressWarning.dataset.previousMeasure = String(snapshot.measure);
      completionDetail += ' · 原进度无法保持';
      window.dispatchEvent(new CustomEvent('practice:progress-missing', {
        detail: { phraseId: snapshot.phraseId, measure: snapshot.measure },
      }));
    }
  } else if (phrases[0]) {
    progressAnchor = null;
    activePhraseId = phrases[0].id;
    activeMeasure = phrases[0].startMeasure;
    lastProgress = { phraseId: phrases[0].id, measure: activeMeasure, title: phrases[0].title };
  }

  currentSourceBytes = session.bytes;
  const rendered = `${phrases.length} / ${phrases.length}`;
  setStatus('complete', '粘贴已解析完成', completionDetail, rendered, 1);
  updateProgressPanel();
  updateActiveCards();
  window.dispatchEvent(new CustomEvent('practice:complete', {
    detail: {
      phrases: phrases.length,
      firstPhraseMs: metrics.firstPhraseMs,
      completeMs: metrics.completeMs,
      progress: lastProgress,
    },
  }));
}

function ingestText(text: string, source = 'api'): void {
  const token = sessionToken + 1;
  sessionToken = token;
  if (lastSession) {
    stopPulse(lastSession);
    lastSession.complete = true;
    if (lastSession.frame !== null) cancelAnimationFrame(lastSession.frame);
  }

  const bytes = new TextEncoder().encode(text).byteLength;
  const snapshot = lastProgress ?? (activePhraseId ? { phraseId: activePhraseId, measure: activeMeasure } : null);
  const current = phraseById(activePhraseId);
  progressAnchor = snapshot
    ? { phraseId: snapshot.phraseId, measure: snapshot.measure, title: current?.headline ?? snapshot.title ?? '原练习乐句' }
    : null;
  const start = performance.now();
  metrics.acceptedAt = start;
  metrics.firstPhraseMs = null;
  metrics.completeMs = null;
  metrics.maxVisibleGapMs = 0;
  metrics.lastVisibleChangeAt = start;
  metrics.parsedPhrases = 0;
  metrics.renderedPhrases = 0;
  metrics.errors.length = 0;

  phrases = [];
  activeMeasure = snapshot?.measure ?? 1;
  pendingMissingProgress = null;
  progressWarning.hidden = true;
  progressWarning.textContent = '';
  if (isPlaying) togglePlayback(false);

  clearPhraseListWithSkeleton(bytes);
  scoreInput.dataset.receivedBytes = String(bytes);
  setStatus(
    'receiving',
    source === 'paste' ? `已收到 ${formatBytes(bytes)}，正在提取首句` : `已接收 ${formatBytes(bytes)}，正在提取首句`,
    '粘贴内容已进入本地解析队列 · 不会无反馈地整段阻塞',
    `${formatBytes(bytes)}`,
    0.03,
  );

  const session: IngestSession = {
    token,
    start,
    bytes,
    parser: new IncrementalPhraseParser(text),
    firstPhraseMs: null,
    parsed: 0,
    rendered: 0,
    lastVisibleAt: start,
    snapshot,
    pulse: null,
    frame: null,
    firstCardInserted: false,
    complete: false,
  };
  lastSession = session;
  metrics.interactiveMs = metrics.interactiveMs ?? performance.now();
  startPulse(session);
  schedulePump(session);
}

function useResolution(resolution: ProgressResolution | null): void {
  if (!resolution) return;
  if (resolution.state === 'missing') {
    pendingMissingProgress = resolution.previous;
    activePhraseId = null;
    activeMeasure = resolution.measure;
    progressWarning.hidden = false;
    progressWarning.textContent = `原练习进度“${resolution.previous.phraseId} · ${formatMeasure(resolution.measure)}”不在当前短谱中，已明确保留但未自动改写。`;
    updateProgressPanel();
    return;
  }
  setProgress(resolution.phrase, resolution.measure, { updateSnapshot: false });
}

function recordInteraction(kind: string): void {
  const started = performance.now();
  // The actual DOM update follows synchronously in each caller. Queue a paint check
  // so the measured value includes the first frame that can reflect the interaction.
  requestAnimationFrame(() => {
    const latency = performance.now() - started;
    metrics.interactionSamples.push(latency);
    if (metrics.interactionSamples.length > 200) metrics.interactionSamples.shift();
    document.documentElement.dataset.lastInteraction = `${kind}:${latency.toFixed(1)}`;
  });
}

function currentAvailablePhrase(): Phrase | null {
  return phraseById(activePhraseId) ?? phrases[0] ?? null;
}

function movePhrase(delta: number): void {
  const current = currentAvailablePhrase();
  if (!current) {
    setStatus('rendering', '乐句切换请求已收到', '首句生成完成后会继续应用这次切换。', `${phrases.length} 句`, 0.08);
    return;
  }
  const index = phrases.findIndex((phrase) => phrase.id === current.id);
  const target = phrases[Math.max(0, Math.min(phrases.length - 1, index + delta))];
  if (target) setProgress(target, target.startMeasure, { user: true });
}

function moveMeasure(delta: number): void {
  const phrase = currentAvailablePhrase();
  if (!phrase) {
    activeMeasure = Math.max(1, activeMeasure + delta);
    updateProgressPanel();
    recordInteraction('move-measure');
    return;
  }
  const numbers = uniqueMeasureNumbers(phrase);
  const currentIndex = numbers.indexOf(nearestMeasure(phrase, activeMeasure));
  const nextIndex = Math.max(0, Math.min(numbers.length - 1, currentIndex + delta));
  const nextMeasure = numbers[nextIndex] ?? activeMeasure + delta;
  setProgress(phrase, nextMeasure, { user: true });
}

function togglePlayback(force?: boolean, user = false): void {
  isPlaying = force ?? !isPlaying;
  if (playbackTimer !== null) {
    window.clearInterval(playbackTimer);
    playbackTimer = null;
  }
  playToggle.setAttribute('aria-pressed', isPlaying ? 'true' : 'false');
  playToggle.classList.toggle('is-playing', isPlaying);
  playIcon.textContent = isPlaying ? '❚❚' : '▶';
  playLabel.textContent = isPlaying ? '暂停' : '播放';
  playbackState.textContent = isPlaying ? '播放中' : '已暂停';
  statusPanel.dataset.playback = isPlaying ? 'playing' : 'paused';
  if (isPlaying) {
    playbackTimer = window.setInterval(() => {
      const phrase = currentAvailablePhrase();
      if (!phrase) return;
      const numbers = uniqueMeasureNumbers(phrase);
      const currentIndex = numbers.indexOf(nearestMeasure(phrase, activeMeasure));
      if (currentIndex >= 0 && currentIndex < numbers.length - 1) {
        activeMeasure = numbers[currentIndex + 1];
        updateProgressPanel();
        updateActiveCards();
        if (lastSession && !lastSession.complete) {
          lastSession.snapshot = { phraseId: phrase.id, measure: activeMeasure };
        }
      }
    }, 780);
  }
  if (user) recordInteraction('play-toggle');
}

function handlePhraseListClick(event: MouseEvent): void {
  const target = event.target;
  if (!(target instanceof Element)) return;
  const measureButton = target.closest<HTMLElement>('[data-measure]');
  if (measureButton) {
    const card = measureButton.closest<HTMLElement>('.phrase-card');
    const phrase = phraseById(card?.dataset.phraseId ?? null);
    const measure = Number(measureButton.dataset.measure);
    if (phrase && Number.isFinite(measure)) {
      setProgress(phrase, measure, { user: true });
      return;
    }
  }
  const selectButton = target.closest<HTMLElement>('[data-testid="select-phrase"]');
  if (selectButton) {
    const phrase = phraseById(selectButton.dataset.phraseId ?? null);
    if (phrase) setProgress(phrase, phrase.startMeasure, { user: true });
    return;
  }
  const card = target.closest<HTMLElement>('.phrase-card');
  if (card && !target.closest('details, summary, button')) {
    const phrase = phraseById(card.dataset.phraseId ?? null);
    if (phrase) setProgress(phrase, phrase.startMeasure, { user: true });
  }
}

function attachEvents(): void {
  scoreInput.addEventListener('paste', (event) => {
    event.preventDefault();
    const text = event.clipboardData?.getData('text/plain') || scoreInput.value;
    if (!text) return;
    scoreInput.value = '';
    ingestText(text, 'paste');
  });

  scoreInput.addEventListener('input', (event) => {
    if (suppressInput) return;
    const value = scoreInput.value;
    if (!value) return;
    const inputEvent = event as InputEvent;
    const fromPaste = inputEvent.inputType === 'insertFromPaste' || inputEvent.inputType === 'insertFromDrop';
    if (fromPaste || value.length > 160) {
      ingestText(value, fromPaste ? 'paste' : 'input');
      if (value.length > 8192) {
        suppressInput = true;
        scoreInput.value = '';
        scoreInput.placeholder = `已接收 ${formatBytes(new TextEncoder().encode(value).byteLength)}；原始文本已进入乐句视图。`;
        suppressInput = false;
      }
    }
  });

  parseInputButton.addEventListener('click', () => {
    const text = scoreInput.value;
    if (text) {
      ingestText(text, 'input');
      recordInteraction('parse-input');
    }
  });

  fileInput.addEventListener('change', async () => {
    const file = fileInput.files?.[0];
    if (!file) return;
    const text = await file.text();
    ingestText(text, 'file');
    fileInput.value = '';
  });

  shortSampleButton.addEventListener('click', () => {
    ingestText(shortScore, 'sample-short');
    recordInteraction('load-short');
  });

  longSampleButton.addEventListener('click', async () => {
    longSampleButton.disabled = true;
    setStatus('receiving', '正在读取本地 400 KiB 合奏谱', '本地静态文件，不经过外网', '准备中', 0.02);
    try {
      const response = await fetch('data/score-400k.txt', { cache: 'no-store' });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      const text = await response.text();
      ingestText(text, 'sample-long');
    } catch (error) {
      metrics.errors.push(error instanceof Error ? error.message : String(error));
      setStatus('error', '本地长谱读取失败', '请确认 data/score-400k.txt 已随构建产物托管。', '0 句', 1);
    } finally {
      longSampleButton.disabled = false;
      recordInteraction('load-long');
    }
  });

  phraseList.addEventListener('click', handlePhraseListClick);

  playToggle.addEventListener('click', () => togglePlayback(undefined, true));
  nextPhraseButton.addEventListener('click', () => {
    movePhrase(1);
    recordInteraction('next-phrase');
  });
  prevPhraseButton.addEventListener('click', () => {
    movePhrase(-1);
    recordInteraction('prev-phrase');
  });
  nextMeasureButton.addEventListener('click', () => {
    moveMeasure(1);
    recordInteraction('next-measure');
  });
  prevMeasureButton.addEventListener('click', () => {
    moveMeasure(-1);
    recordInteraction('prev-measure');
  });

  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible' && lastSession && !lastSession.complete) {
      schedulePump(lastSession);
    }
  });
}

async function loadExternalProgress(): Promise<void> {
  const query = new URLSearchParams(window.location.search);
  const custom = query.get('progress');
  const url = custom || 'data/progress.json';
  try {
    const response = await fetch(url, { cache: 'no-cache' });
    if (!response.ok) return;
    const parsed: unknown = await response.json();
    const normalized = normalizeProgress(parsed);
    if (!normalized) return;
    const phrase = phrases.find((candidate) => candidate.id === normalized.phraseId);
    if (lastSession && !lastSession.complete) return;
    if (phrase) {
      setProgress(phrase, normalized.measure, { updateSnapshot: false });
    } else {
      pendingMissingProgress = normalized;
      lastProgress = { ...normalized };
      activePhraseId = null;
      activeMeasure = normalized.measure;
      progressWarning.hidden = false;
      progressWarning.textContent = `外部练习进度“${normalized.phraseId} · ${formatMeasure(normalized.measure)}”不在当前短谱中，已保留原记录。`;
      updateProgressPanel();
    }
  } catch {
    // A bundled fallback keeps the page usable when progress.json is absent.
  }
}

function exposeApi(): void {
  window.__practicePage = {
    ready: true,
    version: '1.0.0',
    ingestText,
    loadShortSample: () => ingestText(shortScore, 'api-short'),
    loadLongSample: async () => {
      const response = await fetch('data/score-400k.txt', { cache: 'no-store' });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      ingestText(await response.text(), 'api-long');
    },
    getPhrases: () => phrases.map((phrase) => ({ ...phrase, measures: [...phrase.measures] })),
    getProgress: () => (lastProgress ? { ...lastProgress } : null),
    setProgress: (phraseId: string, measure: number) => {
      const phrase = phraseById(phraseId);
      if (!phrase || !Number.isFinite(measure)) return false;
      setProgress(phrase, measure, { user: true });
      return true;
    },
    getStatus: () => ({ ...statusSnapshot }),
    getMetrics: () => ({ ...metrics }),
    interrupt: () => {
      sessionToken += 1;
      if (lastSession) {
        stopPulse(lastSession);
        lastSession.complete = true;
        if (lastSession.frame !== null) cancelAnimationFrame(lastSession.frame);
      }
      setStatus('idle', '处理已停止', '已保留当前已呈现的乐句。', `${phrases.length} 句`, phrases.length ? 1 : 0);
    },
  };
}

function bootstrap(): void {
  attachEvents();
  const parsed = parsePhrases(shortScore);
  phrases = parsed;
  metrics.parsedPhrases = parsed.length;
  metrics.renderedPhrases = parsed.length;
  appendPhrases(parsed);
  renderedCount.textContent = `${parsed.length} / ${parsed.length}`;
  const bundled = normalizeProgress(defaultProgressJson);
  const fallback = initialProgress(parsed);
  if (bundled) {
    lastProgress = { ...bundled };
    const phrase = parsed.find((candidate) => candidate.id === bundled.phraseId);
    if (phrase) {
      setProgress(phrase, bundled.measure, { updateSnapshot: false });
    } else {
      useResolution(resolveProgress(bundled, parsed));
    }
  } else {
    useResolution(fallback);
  }
  setStatus(
    'idle',
    '练习页已就绪',
    `已载入短谱 · ${parsed.length} 个乐句 · ${formatBytes(currentSourceBytes)}`,
    `${parsed.length} 句`,
    1,
  );
  statusProgressBar.style.width = '100%';
  app.dataset.ready = 'true';
  app.setAttribute('aria-busy', 'false');
  exposeApi();
  metrics.interactiveMs = performance.now();
  app.dataset.interactiveMs = metrics.interactiveMs.toFixed(1);
  window.dispatchEvent(new CustomEvent('practice:ready', {
    detail: { interactiveMs: metrics.interactiveMs, phrases: parsed.length },
  }));
  registerLayoutObserver();
  void loadExternalProgress();
}

function registerLayoutObserver(): void {
  try {
    new PerformanceObserver((list) => {
      let total = 0;
      for (const entry of list.getEntries()) {
        const shift = entry as PerformanceEntry & { value?: number; hadRecentInput?: boolean };
        if (!shift.hadRecentInput) total += shift.value ?? 0;
      }
      if (total > 0) {
        document.documentElement.dataset.layoutShift =
          String(Number(document.documentElement.dataset.layoutShift ?? '0') + total);
      }
    }).observe({ type: 'layout-shift', buffered: true });
  } catch {
    // Layout Shift API is optional; the page remains usable without it.
  }
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', bootstrap, { once: true });
} else {
  bootstrap();
}
