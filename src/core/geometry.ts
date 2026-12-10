import type { DotCellType } from './types';

export interface DotPoint {
  dot: number;
  x: number;
  y: number;
}

export const GLYPH_VIEWBOX: Record<DotCellType, { width: number; height: number }> = {
  6: { width: 44, height: 60 },
  8: { width: 44, height: 74 },
};

export const GLYPH_DISPLAY: Record<DotCellType, { width: number; height: number }> = {
  6: { width: 52, height: 71 },
  8: { width: 52, height: 87 },
};

export const DOT_POSITIONS: Record<DotCellType, DotPoint[]> = {
  6: [
    { dot: 1, x: 12, y: 10 },
    { dot: 2, x: 12, y: 28 },
    { dot: 3, x: 12, y: 46 },
    { dot: 4, x: 32, y: 10 },
    { dot: 5, x: 32, y: 28 },
    { dot: 6, x: 32, y: 46 },
  ],
  8: [
    { dot: 1, x: 12, y: 10 },
    { dot: 2, x: 12, y: 28 },
    { dot: 3, x: 12, y: 46 },
    { dot: 7, x: 12, y: 64 },
    { dot: 4, x: 32, y: 10 },
    { dot: 5, x: 32, y: 28 },
    { dot: 6, x: 32, y: 46 },
    { dot: 8, x: 32, y: 64 },
  ],
};

export const CELL_GEOMETRY = {
  columnWidthPx: 148,
  minCellHeightPx: 132,
  coordinateInsetPx: 6,
  symbolLeftPx: 8,
  symbolTopPx: 22,
  markerTopPx: 6,
  markerRightPx: 6,
};

export function dotMask(dots: number[]): number {
  return dots.reduce((mask, dot) => mask | (1 << (dot - 1)), 0);
}

export function brailleUnicode(dots: number[]): string {
  return String.fromCodePoint(0x2800 + dotMask(dots));
}

export function cellKey(row: number, col: number): string {
  return `${row},${col}`;
}

export function parseCellKey(key: string): { row: number; col: number } {
  const [row, col] = key.split(',').map((part) => Number.parseInt(part, 10));
  return { row, col };
}
