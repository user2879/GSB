import '../styles.css';
import { loadBundle, type CorpusBundle } from './data.js';
import { CommentPopup } from './popup.js';
import { runBatchBenchmark, irSignatureFor, type BenchmarkReport } from './batch.js';
import {
  evaluateIconDecisions,
  evaluateRetention,
  evaluateTextFidelity,
} from '../core/metrics.js';
import type { AnnotationComment, RenderSignature } from '../core/types.js';

export interface StationMetrics {
  commentCount: number;
  retention: { denominator: number; numerator: number; rate: number; byKind: Record<string, { labeled: number; retained: number }> };
  text: { charAccuracy: number; exactItemRate: number; exactItems: number; totalItems: number };
  icons: { total: number; show: number; placeholder: number; mismatches: number };
  benchmark200: Pick<BenchmarkReport, 'p50' | 'p95' | 'p99' | 'max' | 'count'> | null;
}

export interface GSBStationApi {
  readonly version: string;
  readonly build: 'public';
  ready: Promise<void>;
  comments: AnnotationComment[];
  hosts: string[];
  openComment: (id: string) => number;
  closePopup: () => void;
  popupText: () => string;
  popupSignature: () => RenderSignature;
  irSignature: (id: string) => RenderSignature;
  runBenchmark: (count?: number) => BenchmarkReport;
  computeMetrics: () => StationMetrics;
  renderSignatureById: (id: string) => { text: string; structures: RenderSignature['structures']; icons: RenderSignature['icons'] };
}

const VERSION = '1.0.0';
let toastTimer: number | undefined;

function seededShuffle<T>(items: T[], seed: number): T[] {
  const result = [...items];
  let state = seed >>> 0;
  const random = () => {
    state = (state + 0x6d2b79f5) | 0;
    let t = Math.imul(state ^ (state >>> 15), 1 | state);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  for (let i = result.length - 1; i > 0; i -= 1) {
    const j = Math.floor(random() * (i + 1));
    [result[i], result[j]] = [result[j], result[i]];
  }
  return result;
}

const CATEGORY_LABELS: Record<AnnotationComment['category'], string> = {
  legal: '合法',
  mixed: '混合',
  adversarial: '对抗',
};

const PIN_SVG_MARKUP =
  '<svg width="13" height="13" viewBox="0 0 24 24" aria-hidden="true"><path d="M12 2C7.6 2 4 5.6 4 10c0 5.2 8 12 8 12s8-6.8 8-12c0-4.4-3.6-8-8-8zm0 7a3 3 0 1 1 0 6 3 3 0 0 1 0-6z" fill="currentColor"/></svg>';

function createCategoryBadge(category: AnnotationComment['category']): HTMLSpanElement {
  const badge = document.createElement('span');
  badge.className = `ci-badge ${category}`;
  badge.textContent = CATEGORY_LABELS[category] ?? category;
  return badge;
}

class StationApp {
  private bundle: CorpusBundle | null = null;
  private order: AnnotationComment[] = [];
  private filtered: AnnotationComment[] = [];
  private activeId: string | null = null;
  private popup: CommentPopup | null = null;
  private signatureCache = new Map<string, RenderSignature>();
  private benchmark200: BenchmarkReport | null = null;
  private filterText = '';

  async init(): Promise<void> {
    this.bundle = await loadBundle();
    this.order = [...this.bundle.comments];
    this.filtered = [...this.order];

    const popupRoot = document.querySelector('[data-testid="comment-popup"]')?.parentElement as HTMLElement;
    this.popup = new CommentPopup(popupRoot, (id) => this.openComment(id));
    this.popup.setOrder(this.order);
    this.popup.setWhitelist(this.bundle.whitelistHosts);

    this.buildMap();
    this.renderList();
    this.bindControls();
    this.computeAndShowMetrics();

    window.GSB = this.buildApi();
  }

  private get comments(): AnnotationComment[] {
    return this.bundle?.comments ?? [];
  }

  private get hosts(): string[] {
    return this.bundle?.whitelistHosts ?? [];
  }

  private buildMap(): void {
    const markerLayer = document.getElementById('map-markers') as HTMLElement;
    const objects = new Map<string, { object: AnnotationComment['object']; count: number }>();
    for (const comment of this.comments) {
      const key = comment.object.id;
      const entry = objects.get(key);
      if (entry) entry.count += 1;
      else objects.set(key, { object: comment.object, count: 1 });
    }
    markerLayer.replaceChildren();
    for (const { object, count } of objects.values()) {
      const button = document.createElement('button');
      button.type = 'button';
      button.className = 'map-marker';
      button.dataset.kind = object.kind;
      button.dataset.objectId = object.id;
      button.style.left = `${object.x}%`;
      button.style.top = `${object.y}%`;
      button.title = `${object.name}（${count} 条批注）`;
      button.setAttribute('aria-label', `${object.name}，${count} 条批注`);
      const pin = document.createElement('span');
      pin.className = 'pin';
      pin.innerHTML = PIN_SVG_MARKUP;
      const markerCount = document.createElement('span');
      markerCount.className = 'marker-count';
      markerCount.textContent = String(count);
      button.append(pin, markerCount);
      button.addEventListener('click', () => {
        this.filterByObject(object.id);
        const first = this.filtered[0];
        if (first) this.openComment(first.id);
      });
      markerLayer.appendChild(button);
    }
  }

  private renderList(): void {
    const list = document.getElementById('comment-list') as HTMLOListElement;
    const keyword = this.filterText.trim().toLowerCase();
    this.filtered = this.order.filter((comment) => {
      if (!keyword) return true;
      return comment.id.toLowerCase().includes(keyword) ||
        comment.object.name.toLowerCase().includes(keyword) ||
        comment.category.includes(keyword) ||
        comment.expectedVisibleText.toLowerCase().includes(keyword);
    });
    list.replaceChildren();
    const fragment = document.createDocumentFragment();
    for (const comment of this.filtered) {
      const item = document.createElement('li');
      const button = document.createElement('button');
      button.type = 'button';
      button.className = 'comment-item';
      button.dataset.commentId = comment.id;
      if (comment.id === this.activeId) button.classList.add('active');
      const preview = comment.expectedVisibleText.length > 46
        ? `${comment.expectedVisibleText.slice(0, 46)}…`
        : comment.expectedVisibleText || '（无可见文字的图标/对抗条目）';
      const top = document.createElement('span');
      top.className = 'ci-top';
      const idEl = document.createElement('span');
      idEl.className = 'ci-id';
      idEl.textContent = comment.id;
      const nameEl = document.createElement('span');
      nameEl.textContent = comment.object.name;
      top.append(idEl, createCategoryBadge(comment.category), nameEl);
      const textEl = document.createElement('span');
      textEl.className = 'ci-text';
      textEl.textContent = preview;
      button.append(top, textEl);
      button.addEventListener('click', () => this.openComment(comment.id));
      item.appendChild(button);
      fragment.appendChild(item);
    }
    list.appendChild(fragment);
    const countEl = document.querySelector<HTMLElement>('[data-testid="metric-count"]');
    if (countEl) countEl.textContent = String(this.comments.length);
  }

  private bindControls(): void {
    document.getElementById('btn-close')?.addEventListener('click', () => this.popup?.close());
    document.getElementById('btn-batch-200')?.addEventListener('click', () => {
      this.benchmark200 = runBatchBenchmark(this.comments, this.hosts, 200, 200);
      this.showBenchmarkToast(this.benchmark200);
      this.computeAndShowMetrics();
    });
    document.getElementById('btn-batch-all')?.addEventListener('click', () => {
      const report = runBatchBenchmark(this.comments, this.hosts, this.comments.length, 200);
      this.toast(`全量 ${report.count} 条已按 200 条窗口完成渲染准备，P95=${report.p95.toFixed(2)} ms`);
      this.computeAndShowMetrics();
    });
    document.getElementById('btn-shuffle')?.addEventListener('click', () => {
      this.order = seededShuffle(this.comments, Date.now() & 0xffffffff);
      this.popup?.setOrder(this.order);
      this.renderList();
      this.toast('已按确定性随机顺序重排队列；单条渲染结果不随顺序变化');
    });
    const filter = document.getElementById('comment-filter') as HTMLInputElement;
    filter.addEventListener('input', () => {
      this.filterText = filter.value;
      this.renderList();
    });
  }

  private filterByObject(objectId: string): void {
    const filter = document.getElementById('comment-filter') as HTMLInputElement;
    filter.value = '';
    this.filterText = '';
    this.filtered = this.order.filter((comment) => comment.object.id === objectId);
    this.renderList();
  }

  openComment(id: string): number {
    const comment = this.comments.find((item) => item.id === id);
    if (!comment || !this.popup) return -1;
    this.activeId = id;
    this.popup.setOrder(this.filtered.length > 0 ? this.filtered : this.order);
    const elapsed = this.popup.open(comment);
    document.querySelectorAll('.comment-item.active').forEach((el) => el.classList.remove('active'));
    const activeButton = document.querySelector(`.comment-item[data-comment-id="${CSS.escape(id)}"]`);
    activeButton?.classList.add('active');
    activeButton?.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
    return elapsed;
  }

  closePopup(): void {
    this.popup?.close();
    this.activeId = null;
  }

  private getSignature(id: string): RenderSignature {
    const cached = this.signatureCache.get(id);
    if (cached) return cached;
    const comment = this.comments.find((item) => item.id === id);
    if (!comment) throw new Error(`未知批注 ${id}`);
    const signature = irSignatureFor(comment, this.hosts);
    this.signatureCache.set(id, signature);
    return signature;
  }

  private computeMetrics(): StationMetrics {
    const signatures = new Map<string, RenderSignature>();
    for (const comment of this.comments) signatures.set(comment.id, this.getSignature(comment.id));
    const retention = evaluateRetention(this.comments, signatures);
    const text = evaluateTextFidelity(this.comments, signatures);
    const icons = evaluateIconDecisions(this.comments, signatures);
    return {
      commentCount: this.comments.length,
      retention,
      text: {
        charAccuracy: Number(text.charAccuracy.toFixed(6)),
        exactItemRate: Number(text.exactItemRate.toFixed(6)),
        exactItems: text.exactItems,
        totalItems: text.totalItems,
      },
      icons: { total: icons.total, show: icons.show, placeholder: icons.placeholder, mismatches: icons.mismatches.length },
      benchmark200: this.benchmark200
        ? { p50: this.benchmark200.p50, p95: this.benchmark200.p95, p99: this.benchmark200.p99, max: this.benchmark200.max, count: this.benchmark200.count }
        : null,
    };
  }

  private computeAndShowMetrics(): void {
    const metrics = this.computeMetrics();
    const retentionEl = document.querySelector('[data-testid="metric-retention"]') as HTMLElement;
    const textEl = document.querySelector('[data-testid="metric-text"]') as HTMLElement;
    const iconsEl = document.querySelector('[data-testid="metric-icons"]') as HTMLElement;
    const p95El = document.querySelector('[data-testid="metric-p95"]') as HTMLElement;
    const securityEl = document.querySelector('[data-testid="metric-security"]') as HTMLElement;
    retentionEl.textContent = `${(metrics.retention.rate * 100).toFixed(2)}%（${metrics.retention.numerator}/${metrics.retention.denominator}）`;
    textEl.textContent = `${(metrics.text.charAccuracy * 100).toFixed(2)}%（逐条 ${metrics.text.exactItems}/${metrics.text.totalItems}）`;
    iconsEl.textContent = `${metrics.icons.show} / ${metrics.icons.placeholder}`;
    p95El.textContent = metrics.benchmark200 ? `${metrics.benchmark200.p95.toFixed(2)} ms` : '点击批量提交';
    if (metrics.icons.mismatches > 0 || metrics.retention.rate < 0.95 || metrics.text.charAccuracy < 0.99) {
      securityEl.textContent = '指标异常';
      securityEl.parentElement?.setAttribute('data-state', 'fail');
    } else {
      securityEl.textContent = '内核 0 执行（待浏览器核验）';
      securityEl.parentElement?.removeAttribute('data-state');
    }
  }

  private showBenchmarkToast(report: BenchmarkReport): void {
    this.toast(`200 条窗口完成：P50=${report.p50.toFixed(2)}ms P95=${report.p95.toFixed(2)}ms P99=${report.p99.toFixed(2)}ms max=${report.max.toFixed(2)}ms`);
  }

  private toast(message: string): void {
    const toast = document.getElementById('toast') as HTMLElement;
    toast.textContent = message;
    toast.hidden = false;
    window.clearTimeout(toastTimer);
    toastTimer = window.setTimeout(() => {
      toast.hidden = true;
    }, 4200);
  }

  private buildApi(): GSBStationApi {
    const app = this;
    return {
      version: VERSION,
      build: 'public',
      ready: Promise.resolve(),
      get comments() { return app.comments; },
      get hosts() { return app.hosts; },
      openComment: (id) => app.openComment(id),
      closePopup: () => app.closePopup(),
      popupText: () => app.popup?.contentEl.textContent ?? '',
      popupSignature: () => app.popup?.domSignature ?? { text: '', structures: [], icons: [], counts: {} as RenderSignature['counts'] },
      irSignature: (id) => app.getSignature(id),
      runBenchmark: (count = 200) => {
        const report = runBatchBenchmark(app.comments, app.hosts, count, 200);
        if (count === 200) app.benchmark200 = report;
        return report;
      },
      computeMetrics: () => app.computeMetrics(),
      renderSignatureById: (id) => {
        const signature = app.getSignature(id);
        return { text: signature.text, structures: signature.structures, icons: signature.icons };
      },
    };
  }
}

const station = new StationApp();
station.init().catch((error: unknown) => {
  const message = error instanceof Error ? error.message : String(error);
  const toast = document.getElementById('toast');
  if (toast) {
    toast.textContent = `站点数据加载失败：${message}`;
    toast.hidden = false;
  }
  console.error('[GSB] station init failed', error);
});
