export const DOT_POSITIONS = {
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

export const GLYPH_VIEWBOX = {
  6: { width: 44, height: 60, displayWidth: 52, displayHeight: 71 },
  8: { width: 44, height: 74, displayWidth: 52, displayHeight: 87 },
};

export function dotMask(dots) {
  return dots.reduce((mask, dot) => mask | (1 << (dot - 1)), 0);
}

export function brailleUnicode(dots) {
  return String.fromCodePoint(0x2800 + dotMask(dots));
}

export function mulberry32(seed) {
  let state = seed >>> 0;
  return function random() {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = state;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export function buildGlyphSvg(cellType, dots) {
  const geometry = GLYPH_VIEWBOX[cellType];
  const raised = new Set(dots);
  const wells = DOT_POSITIONS[cellType]
    .map((point) => `<circle cx="${point.x}" cy="${point.y}" r="5.4" fill="none" stroke="#b6c2d2" stroke-width="1.1"/>`)
    .join('');
  const raisedDots = DOT_POSITIONS[cellType]
    .filter((point) => raised.has(point.dot))
    .map((point) => `<circle cx="${point.x}" cy="${point.y}" r="6.4" fill="#16202e"/>`)
    .join('');
  const mask = dotMask(dots);
  const label = `${cellType}点阵单元 点位掩码 ${mask} 点位 ${[...dots].sort((a, b) => a - b).join('-')}`;
  return `<?xml version="1.0" encoding="UTF-8"?>
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${geometry.width} ${geometry.height}" width="${geometry.displayWidth}" height="${geometry.displayHeight}" role="img" aria-label="${label}">
  <rect x="0.5" y="0.5" width="${geometry.width - 1}" height="${geometry.height - 1}" rx="6" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  ${wells}
  ${raisedDots}
</svg>
`;
}
