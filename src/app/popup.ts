import { mountComment } from '../core/dom-render.js';
import { signatureFromDom } from '../core/metrics.js';
import type { AnnotationComment, RenderSignature } from '../core/types.js';

/** 弹窗控制器：只负责把一条批注的安全 IR 挂载进真实弹窗 DOM。 */
export class CommentPopup {
  readonly backdrop: HTMLElement;
  readonly titleEl: HTMLElement;
  readonly metaEl: HTMLElement;
  readonly contentEl: HTMLElement;
  readonly iconsEl: HTMLElement;
  readonly latencyEl: HTMLElement;
  private current: AnnotationComment | null = null;
  private order: AnnotationComment[] = [];
  private hosts: readonly string[] = [];
  private onNavigate?: (id: string) => void;

  constructor(root: HTMLElement, onNavigate?: (id: string) => void) {
    this.backdrop = root;
    this.titleEl = root.querySelector('[data-testid="popup-title"]') as HTMLElement;
    this.metaEl = root.querySelector('[data-testid="popup-meta"]') as HTMLElement;
    this.contentEl = root.querySelector('[data-testid="comment-content"]') as HTMLElement;
    this.iconsEl = root.querySelector('[data-testid="popup-icons"]') as HTMLElement;
    this.latencyEl = root.querySelector('[data-testid="popup-latency"]') as HTMLElement;
    this.onNavigate = onNavigate;
    root.querySelector('#btn-close')?.addEventListener('click', () => this.close());
    root.querySelector('#btn-prev')?.addEventListener('click', () => this.navigate(-1));
    root.querySelector('#btn-next')?.addEventListener('click', () => this.navigate(1));
    document.addEventListener('keydown', (event) => {
      if (this.backdrop.hidden) return;
      if (event.key === 'Escape') this.close();
      if (event.key === 'ArrowLeft') this.navigate(-1);
      if (event.key === 'ArrowRight') this.navigate(1);
    });
    this.backdrop.addEventListener('click', (event) => {
      if (event.target === this.backdrop) this.close();
    });
  }

  setOrder(comments: AnnotationComment[]): void {
    this.order = comments;
  }

  setWhitelist(hosts: readonly string[]): void {
    this.hosts = hosts;
  }

  get currentId(): string | null {
    return this.current?.id ?? null;
  }

  get domSignature(): RenderSignature {
    return signatureFromDom(this.contentEl);
  }

  open(comment: AnnotationComment): number {
    this.current = comment;
    const started = performance.now();
    const result = mountComment(comment.source, this.hosts, this.contentEl);
    const elapsed = performance.now() - started;

    this.titleEl.textContent = `${comment.object.name} · ${comment.id}`;
    const tags = comment.attackTags.length ? `对抗手法：${comment.attackTags.join('、')}` : '标准批注';
    this.metaEl.textContent = `${comment.object.id}（${comment.object.kind}） · 类别 ${comment.category} · ${tags}`;
    this.latencyEl.textContent = `本次弹窗渲染 ${elapsed.toFixed(2)} ms`;
    const show = result.icons.filter((icon) => icon.decision === 'show').length;
    const placeholder = result.icons.length - show;
    this.iconsEl.innerHTML = '';
    const legend = document.createElement('span');
    legend.className = 'icon-legend';
    legend.innerHTML =
      `<span class="legend-item"><i class="legend-swatch show"></i>白名单显示 ${show}</span>` +
      `<span class="legend-item"><i class="legend-swatch placeholder"></i>占位 ${placeholder}</span>`;
    this.iconsEl.appendChild(legend);

    this.backdrop.hidden = false;
    document.body.style.overflow = 'hidden';
    return elapsed;
  }

  close(): void {
    this.backdrop.hidden = true;
    document.body.style.overflow = '';
    this.current = null;
  }

  private navigate(delta: number): void {
    if (!this.current || this.order.length === 0) return;
    const index = this.order.findIndex((comment) => comment.id === this.current?.id);
    if (index === -1) return;
    const nextIndex = (index + delta + this.order.length) % this.order.length;
    const next = this.order[nextIndex];
    this.onNavigate?.(next.id);
  }
}
