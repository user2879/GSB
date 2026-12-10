import type { HostAllowlist, UrlDecision, UrlKind } from './types.js';

interface NormalizedHost {
  hostname: string;
  host: string;
  protocol: 'http:' | 'https:' | null;
  explicitPort: boolean;
}

const IMAGE_EXTENSIONS = new Set(['.avif', '.gif', '.jpeg', '.jpg', '.png', '.svg', '.webp']);

function normalizeHostEntry(entry: string): NormalizedHost | null {
  const raw = entry.trim();
  if (!raw || raw.includes('*') || raw.includes('@')) return null;

  const hasProtocol = /^[a-z][a-z0-9+.-]*:\/\//i.test(raw);
  const candidate = hasProtocol
    ? raw
    : raw.startsWith('//')
      ? `https:${raw}`
      : raw.includes('/')
        ? `https://${raw}`
        : `https://${raw}`;

  let url: URL;
  try {
    url = new URL(candidate);
  } catch {
    return null;
  }
  if (url.protocol !== 'http:' && url.protocol !== 'https:') return null;
  if (!url.hostname || url.username || url.password) return null;

  return {
    hostname: url.hostname.toLowerCase(),
    host: url.host.toLowerCase(),
    protocol: hasProtocol ? (url.protocol as 'http:' | 'https:') : null,
    explicitPort: url.port !== '',
  };
}

function resolveBase(baseUrl: string | undefined): URL | null {
  const value = baseUrl ?? (typeof document !== 'undefined' ? document.baseURI : undefined);
  if (!value) return null;
  try {
    return new URL(value);
  } catch {
    return null;
  }
}

function matchesExternalHost(url: URL, allowlist: readonly string[]): boolean {
  const hostname = url.hostname.toLowerCase();
  const host = url.host.toLowerCase();
  for (const entry of allowlist) {
    const allowed = normalizeHostEntry(entry);
    if (!allowed) continue;
    if (allowed.protocol && allowed.protocol !== url.protocol) continue;
    if (allowed.explicitPort) {
      if (host === allowed.host) return true;
      continue;
    }
    if (url.port !== '') continue;
    if (hostname === allowed.hostname) return true;
  }
  return false;
}

function matchesSameOriginImage(
  url: URL,
  base: URL | null,
  prefixes: readonly string[] | undefined,
): boolean {
  if (!base || url.origin !== base.origin || !prefixes?.length) return false;
  const baseDirectory = base.pathname.endsWith('/')
    ? base.pathname
    : `${base.pathname.slice(0, base.pathname.lastIndexOf('/') + 1)}`;
  const path = (url.pathname.startsWith(baseDirectory)
    ? url.pathname.slice(baseDirectory.length)
    : url.pathname.replace(/^\/+/, ''));
  const normalizedPrefixes = prefixes
    .map((prefix) => prefix.trim().replace(/^\/+/, ''))
    .filter(Boolean);
  if (!normalizedPrefixes.some((prefix) => path.startsWith(prefix))) return false;
  const finalSegment = path.slice(path.lastIndexOf('/') + 1).toLowerCase();
  const dot = finalSegment.lastIndexOf('.');
  return dot >= 0 && IMAGE_EXTENSIONS.has(finalSegment.slice(dot));
}

/**
 * Resolve and authorize a URL from untrusted content.
 *
 * The host list is exact: case-insensitive hostname equality, no subdomain or
 * suffix matching. A host entry without a port only authorizes the protocol's
 * default port. Relative resources are denied unless they match the explicit
 * same-origin image prefixes in the allowlist.
 */
export function decideUrl(
  rawValue: string,
  kind: UrlKind,
  allowlist: HostAllowlist,
  baseUrl?: string,
): UrlDecision {
  const raw = rawValue.trim();
  if (!raw) return { allowed: false, reason: 'empty' };

  const compactSchemeCandidate = raw.replace(/[\u0000-\u0020\u007f-\u009f]/g, '');
  const schemeMatch = /^([a-z][a-z0-9+.-]*):/i.exec(compactSchemeCandidate);
  if (schemeMatch) {
    const scheme = schemeMatch[1]?.toLowerCase();
    if (scheme !== 'http' && scheme !== 'https') {
      return { allowed: false, reason: 'protocol' };
    }
  }

  if (raw.startsWith('#')) return { allowed: false, reason: 'fragment-navigation' };

  const base = resolveBase(baseUrl);
  let url: URL;
  try {
    url = new URL(raw, base ?? undefined);
  } catch {
    return { allowed: false, reason: 'invalid-url' };
  }

  if (url.protocol !== 'http:' && url.protocol !== 'https:') {
    return { allowed: false, reason: 'protocol' };
  }
  if (url.username || url.password) return { allowed: false, reason: 'userinfo' };

  if (kind === 'image' && matchesSameOriginImage(url, base, allowlist.sameOriginImagePrefixes)) {
    return { allowed: true, value: raw, reason: 'same-origin-image', host: url.host };
  }

  const hosts = kind === 'image' ? allowlist.imageHosts : allowlist.linkHosts;
  if (!matchesExternalHost(url, hosts)) {
    return { allowed: false, reason: 'host-not-allowed', host: url.host };
  }

  return { allowed: true, value: raw, reason: 'allowlisted-host', host: url.host };
}

export function isHostAllowlisted(
  rawValue: string,
  kind: UrlKind,
  allowlist: HostAllowlist,
  baseUrl?: string,
): boolean {
  return decideUrl(rawValue, kind, allowlist, baseUrl).allowed;
}
