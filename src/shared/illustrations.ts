import type { IllustrationManifest } from './types';

export function localIllustrationPath(file: string): string {
  return `../illustrations/${file}`;
}

export function placeholderSvg(file: string, sourceHost: string): string {
  const label = file.replace(/\.svg$/i, '');
  return `<svg xmlns="http://www.w3.org/2000/svg" width="320" height="200" viewBox="0 0 320 200" role="img" aria-label="${label}">
  <rect width="320" height="200" fill="#eaf2fc"/>
  <rect x="1" y="1" width="318" height="198" fill="none" stroke="#9db8d6" stroke-width="2" rx="10"/>
  <circle cx="60" cy="60" r="22" fill="#b9d2ee"/>
  <path d="M30 160 L110 96 L160 140 L210 104 L290 160 Z" fill="#c7dcf2"/>
  <text x="160" y="184" text-anchor="middle" font-family="sans-serif" font-size="13" fill="#14487d">${label} · ${sourceHost}</text>
</svg>
`;
}

export function buildRewriteMap(manifest: IllustrationManifest): Map<string, string> {
  const map = new Map<string, string>();
  for (const entry of manifest.illustrations) {
    if (entry.allowed) map.set(entry.file, localIllustrationPath(entry.file));
  }
  return map;
}
