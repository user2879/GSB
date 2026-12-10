import { frame } from '../core/scheduler';
import { h, on } from './dom';

export interface VirtualListOptions<T> {
  getKey: (item: T) => string;
  renderItem: (item: T) => HTMLElement;
  itemHeight: number;
  overscan?: number;
}

export class VirtualList<T> {
  readonly element: HTMLElement;
  private readonly spacer: HTMLElement;
  private readonly viewport: HTMLElement;
  private items: readonly T[] = [];
  private readonly keyToItem = new Map<string, T>();
  private readonly rendered = new Map<string, HTMLElement>();
  private readonly itemHeight: number;
  private readonly overscan: number;
  private rafPending = false;
  private readonly disposers: Array<() => void> = [];

  constructor(options: VirtualListOptions<T>) {
    this.itemHeight = options.itemHeight;
    this.overscan = options.overscan ?? 6;
    this.element = h('div', { class: 'vl-root', role: 'list' });
    this.viewport = h('div', { class: 'vl-viewport' });
    this.spacer = h('div', { class: 'vl-spacer' });
    this.viewport.append(this.spacer);
    this.element.append(this.viewport);
    this.getRenderItem = options.renderItem;
    this.getKey = options.getKey;
    this.disposers.push(
      on(this.viewport, 'scroll', () => this.scheduleRender(), { passive: true }),
    );
  }

  private readonly getKey: (item: T) => string;
  private readonly getRenderItem: (item: T) => HTMLElement;

  setItems(items: readonly T[]): void {
    this.items = items;
    this.keyToItem.clear();
    for (const item of items) this.keyToItem.set(this.getKey(item), item);
    this.spacer.style.height = `${items.length * this.itemHeight}px`;
    this.scheduleRender(true);
  }

  scrollToKey(key: string): void {
    const index = this.items.findIndex((item) => this.getKey(item) === key);
    if (index < 0) return;
    this.viewport.scrollTop = index * this.itemHeight;
    this.scheduleRender(true);
  }

  private scheduleRender(immediate = false): void {
    if (this.rafPending) return;
    this.rafPending = true;
    const run = () => {
      this.rafPending = false;
      this.render();
    };
    if (immediate) {
      void frame().then(run);
    } else {
      requestAnimationFrame(run);
    }
  }

  private render(): void {
    const scrollTop = this.viewport.scrollTop;
    const viewHeight = this.viewport.clientHeight || 480;
    const start = Math.max(0, Math.floor(scrollTop / this.itemHeight) - this.overscan);
    const end = Math.min(
      this.items.length,
      Math.ceil((scrollTop + viewHeight) / this.itemHeight) + this.overscan,
    );
    const visibleKeys = new Set<string>();
    for (let index = start; index < end; index += 1) {
      const item = this.items[index];
      const key = this.getKey(item);
      visibleKeys.add(key);
      let node = this.rendered.get(key);
      if (!node) {
        node = this.getRenderItem(item);
        node.style.position = 'absolute';
        node.style.top = `${index * this.itemHeight}px`;
        node.style.height = `${this.itemHeight}px`;
        node.style.width = '100%';
        this.viewport.append(node);
        this.rendered.set(key, node);
      } else if (node.style.top !== `${index * this.itemHeight}px`) {
        node.style.top = `${index * this.itemHeight}px`;
      }
    }
    for (const [key, node] of this.rendered) {
      if (!visibleKeys.has(key)) {
        node.remove();
        this.rendered.delete(key);
      }
    }
  }

  dispose(): void {
    for (const dispose of this.disposers) dispose();
    this.rendered.forEach((node) => node.remove());
    this.rendered.clear();
  }
}
