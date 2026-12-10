import type { ResourceWhitelist } from './types';

const BASE = import.meta.env.BASE_URL || './';
const BOOTSTRAP_PATHS = ['data/resource-whitelist.json', 'data/manifest.json'];

let whitelistPromise: Promise<ResourceWhitelist> | null = null;
const allowedPaths = new Set<string>(BOOTSTRAP_PATHS);
let whitelistData: ResourceWhitelist | null = null;

function normalizePath(path: string): string {
  return path.replace(/^\.\//, '').replace(/^\/+/, '');
}

export function publicUrl(path: string): string {
  const normalized = normalizePath(path);
  return `${BASE}${normalized}`;
}

export function isPublicPathAllowed(path: string): boolean {
  const normalized = normalizePath(path);
  if (allowedPaths.has(normalized)) return true;
  if (!whitelistData) return false;
  if (whitelistData.exactPaths.includes(normalized)) return true;
  return whitelistData.prefixes.some((prefix) => normalized.startsWith(prefix));
}

export function loadWhitelist(): Promise<ResourceWhitelist> {
  if (whitelistPromise) return whitelistPromise;
  whitelistPromise = fetch(publicUrl('data/resource-whitelist.json'), { cache: 'no-store' })
    .then((response) => {
      if (!response.ok) throw new Error(`whitelist HTTP ${response.status}`);
      return response.json() as Promise<ResourceWhitelist>;
    })
    .then((list) => {
      whitelistData = list;
      for (const path of list.bootstrapPaths ?? []) allowedPaths.add(normalizePath(path));
      for (const path of list.exactPaths ?? []) allowedPaths.add(normalizePath(path));
      for (const glyph of list.glyphs) allowedPaths.add(normalizePath(glyph.path));
      for (const manuscript of list.manuscripts) allowedPaths.add(normalizePath(manuscript.path));
      return list;
    });
  return whitelistPromise;
}

export async function fetchPublicJson<T>(path: string): Promise<T> {
  await loadWhitelist();
  const normalized = normalizePath(path);
  if (!isPublicPathAllowed(normalized)) {
    throw new Error(`refused non-whitelisted public path: ${normalized}`);
  }
  const response = await fetch(publicUrl(normalized), { cache: 'no-store' });
  if (!response.ok) throw new Error(`fetch ${normalized} failed: HTTP ${response.status}`);
  return (await response.json()) as T;
}

export function glyphSrc(glyphPath: string): string | null {
  const normalized = normalizePath(glyphPath);
  if (!isPublicPathAllowed(normalized)) return null;
  return publicUrl(normalized);
}

export function resetPublicResourceStateForTest(): void {
  whitelistPromise = null;
  whitelistData = null;
  allowedPaths.clear();
  for (const path of BOOTSTRAP_PATHS) allowedPaths.add(path);
}
