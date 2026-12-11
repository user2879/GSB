import type { Point } from './types';

export function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

export function snapToGrid(value: number, grid: number): number {
  return Math.round(value / grid) * grid;
}

export function clientToWorld(
  clientX: number,
  clientY: number,
  rect: DOMRect,
  width: number,
  height: number,
  grid: number,
): Point {
  const relativeX = clamp((clientX - rect.left) / rect.width, 0, 1);
  const relativeY = clamp((clientY - rect.top) / rect.height, 0, 1);
  const worldX = clamp(snapToGrid(relativeX * width, grid), 0, width);
  const worldY = clamp(snapToGrid(relativeY * height, grid), 0, height);
  return { x: worldX, y: worldY };
}
