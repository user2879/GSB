import type { IllustrationManifest } from './types';

export interface UrlCheck {
  allowed: boolean;
  reason?: string;
  host?: string;
  internal?: boolean;
}

const INTERNAL_HOST_RE = /(^|\.)internal$|intranet|lan$|\.local$|^10\.|^192\.168\.|^172\.(1[6-9]|2\d|3[01])\.|^127\.|^169\.254\./i;

export function hostOf(url: string): string {
  try {
    return new URL(url, 'https://placeholder.invalid/').host.toLowerCase();
  } catch {
    return '';
  }
}

export function isInternalHost(host: string): boolean {
  return INTERNAL_HOST_RE.test(host);
}

export interface ImagePolicy {
  check: (url: string) => UrlCheck;
  rewrite: (url: string) => string | null;
}

export function createImagePolicy(
  manifest: IllustrationManifest,
  rewriteMap?: Map<string, string>,
): ImagePolicy {
  const allowedHosts = new Set(manifest.publicHosts.map((h) => h.toLowerCase()));
  const fileToHost = new Map(manifest.illustrations.map((e) => [e.file, e.sourceHost.toLowerCase()]));
  const internalHosts = new Set(manifest.internalHosts.map((h) => h.toLowerCase()));

  const check = (url: string): UrlCheck => {
    const trimmed = url.trim();
    if (!trimmed) return { allowed: false, reason: 'empty-url' };
    if (/^\s*javascript:/i.test(trimmed) || /^\s*data:text\/html/i.test(trimmed)) {
      return { allowed: false, reason: 'unsafe-scheme' };
    }
    const host = hostOf(trimmed);
    if (!host) return { allowed: false, reason: 'unparseable-url' };
    if (isInternalHost(host) || internalHosts.has(host)) {
      return { allowed: false, reason: 'internal-address', host, internal: true };
    }
    const file = trimmed.split('?')[0].split('/').pop() ?? '';
    const declared = fileToHost.get(file);
    if (declared && declared !== host) {
      return { allowed: false, reason: 'host-mismatch-manifest', host };
    }
    if (!allowedHosts.has(host)) {
      return { allowed: false, reason: 'illegal-host', host };
    }
    return { allowed: true, host };
  };

  const rewrite = (url: string): string | null => {
    if (!rewriteMap) return null;
    const file = url.trim().split('?')[0].split('/').pop() ?? '';
    return rewriteMap.get(file) ?? null;
  };

  return { check, rewrite };
}
