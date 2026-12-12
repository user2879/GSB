import type { WorldPoint } from './types';

export const COMMUNITY_COLORS = [
  '#2f6f63',
  '#b46b32',
  '#506fae',
  '#a45176',
  '#7b6b2f',
  '#3e837d',
  '#8a5a3f',
  '#5d697f',
  '#94701f',
  '#4b7943',
  '#785897',
  '#ad5c4d',
  '#2f798b',
  '#70643e'
];

export const TYPE_COLORS = [
  '#2f6f63',
  '#bd7137',
  '#5577b8',
  '#a7587d',
  '#82802f',
  '#4d8a84',
  '#895f43'
];

export function clamp(value: number, min: number, max: number): number {
  return value < min ? min : value > max ? max : value;
}

export function lerp(a: number, b: number, t: number): number {
  return a + (b - a) * t;
}

export function hashNumber(text: string): number {
  let hash = 2166136261;
  for (let i = 0; i < text.length; i++) {
    hash ^= text.charCodeAt(i);
    hash = Math.imul(hash, 16777619);
  }
  return hash >>> 0;
}

export function communityColor(community: string): string {
  return COMMUNITY_COLORS[hashNumber(community) % COMMUNITY_COLORS.length];
}

export function typeColor(type: string, allTypes: string[]): string {
  const index = allTypes.indexOf(type);
  return TYPE_COLORS[(index < 0 ? hashNumber(type) : index) % TYPE_COLORS.length];
}

export function formatNumber(value: number): string {
  return new Intl.NumberFormat('zh-CN').format(value);
}

export function formatCoordinate(value: number): string {
  return Number.isFinite(value) ? value.toFixed(1) : '0.0';
}

export function percentile(values: number[], ratio: number): number {
  if (values.length === 0) return 0;
  const sorted = values.slice().sort((a, b) => a - b);
  const index = clamp(Math.ceil(sorted.length * ratio) - 1, 0, sorted.length - 1);
  return sorted[index];
}

export function escapeHtml(value: string): string {
  return value
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#039;');
}

export function shortName(value: string, max = 24): string {
  return value.length > max ? `${value.slice(0, max - 1)}…` : value;
}

export function copyFilter(filter: { types: string[]; minStrength: number; maxStrength: number }) {
  return {
    types: filter.types.slice(),
    minStrength: filter.minStrength,
    maxStrength: filter.maxStrength
  };
}

export function convexHull(points: WorldPoint[]): WorldPoint[] {
  if (points.length <= 1) return points.slice();
  const sorted = points
    .slice()
    .sort((a, b) => (a.x === b.x ? a.y - b.y : a.x - b.x));
  const cross = (origin: WorldPoint, a: WorldPoint, b: WorldPoint) =>
    (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
  const lower: WorldPoint[] = [];
  for (const point of sorted) {
    while (lower.length >= 2 && cross(lower[lower.length - 2], lower[lower.length - 1], point) <= 0) lower.pop();
    lower.push(point);
  }
  const upper: WorldPoint[] = [];
  for (let i = sorted.length - 1; i >= 0; i--) {
    const point = sorted[i];
    while (upper.length >= 2 && cross(upper[upper.length - 2], upper[upper.length - 1], point) <= 0) upper.pop();
    upper.push(point);
  }
  lower.pop();
  upper.pop();
  return lower.concat(upper);
}

export function roundStrength(value: number): number {
  return Math.round(clamp(value, 0, 1) * 100) / 100;
}

export function nextPaint(): Promise<number> {
  return new Promise((resolve) => {
    requestAnimationFrame(() => {
      requestAnimationFrame(() => resolve(performance.now()));
    });
  });
}
