import type { BBox, Point } from './types';

export const SVG_NS = 'http://www.w3.org/2000/svg';

export function svg<K extends keyof SVGElementTagNameMap>(
  tag: K,
  attrs: Record<string, string | number | undefined> = {},
  content?: string,
): SVGElementTagNameMap[K] {
  const node = document.createElementNS(SVG_NS, tag);
  for (const [name, value] of Object.entries(attrs)) {
    if (value !== undefined) node.setAttribute(name, String(value));
  }
  if (content !== undefined) node.textContent = content;
  return node;
}

export function el<K extends keyof HTMLElementTagNameMap>(
  tag: K,
  attrs: Record<string, string | number | undefined> = {},
  content?: string,
): HTMLElementTagNameMap[K] {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(attrs)) {
    if (value !== undefined) node.setAttribute(name, String(value));
  }
  if (content !== undefined) node.textContent = content;
  return node;
}

export function nextFrame(): Promise<void> {
  return new Promise((resolve) => requestAnimationFrame(() => resolve()));
}

export async function settleFrames(count = 2): Promise<void> {
  for (let index = 0; index < count; index += 1) await nextFrame();
}

export function bboxOfPoints(points: Point[], padding = 0): BBox {
  if (points.length === 0) return { x: 0, y: 0, width: 0, height: 0 };
  const xs = points.map(([x]) => x);
  const ys = points.map(([, y]) => y);
  const left = Math.min(...xs) - padding;
  const top = Math.min(...ys) - padding;
  return {
    x: round(left),
    y: round(top),
    width: round(Math.max(...xs) + padding - left),
    height: round(Math.max(...ys) + padding - top),
  };
}

export function unionBBox(boxes: BBox[]): BBox | null {
  if (boxes.length === 0) return null;
  const left = Math.min(...boxes.map((box) => box.x));
  const top = Math.min(...boxes.map((box) => box.y));
  const right = Math.max(...boxes.map((box) => box.x + box.width));
  const bottom = Math.max(...boxes.map((box) => box.y + box.height));
  return { x: round(left), y: round(top), width: round(right - left), height: round(bottom - top) };
}

export function round(value: number): number {
  return Math.round(value * 100) / 100;
}

export function normalizeSheetId(raw: string, count: number): string {
  const trimmed = raw.trim().toUpperCase();
  const numeric = trimmed.match(/(?:H[-\s]?)?(\d{1,3})/);
  if (numeric) {
    const value = Math.max(1, Math.min(count, Number(numeric[1])));
    return `H${String(value).padStart(3, '0')}`;
  }
  return 'H001';
}

export function stateLabel(state: string): string {
  if (state === 'empty-braille') return '盲文注记为空';
  if (state === 'single-point') return '轮廓仅 1 个点';
  if (state === 'missing-symbol') return '引用符号缺失';
  if (state === 'loading') return '正在取得本图幅';
  if (state === 'error') return '图幅载入失败';
  return '资料正常';
}

export function clone<T>(value: T): T {
  return JSON.parse(JSON.stringify(value)) as T;
}
