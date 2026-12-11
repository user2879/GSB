import type { RejectCode } from './types';

export class FragmentPolicyError extends Error {
  readonly code: RejectCode;

  constructor(code: RejectCode, message: string) {
    super(message);
    this.name = 'FragmentPolicyError';
    this.code = code;
  }
}

export interface ResolvedUrl {
  href: string;
  targetKey: string;
  url: URL | null;
  dataUri: boolean;
  protocolRelative: boolean;
  sameOrigin: boolean;
}

const DATA_IMAGE_RE = /^data:image\/(?:png|jpeg|webp|gif|avif);base64,([a-z0-9+/=\s]+)$/i;
const DATA_AUDIO_RE = /^data:audio\/(?:wav|x-wav|mpeg|ogg|mp4|aac|flac|webm);base64,([a-z0-9+/=\s]+)$/i;
const SCHEME_RE = /^[a-z][a-z0-9+.-]*:/i;

export function normalizeHosts(input: unknown): string[] {
  const raw = Array.isArray(input)
    ? input
    : input && typeof input === 'object' && Array.isArray((input as { hosts?: unknown }).hosts)
      ? ((input as { hosts: unknown[] }).hosts)
      : [];
  const result = new Set<string>();
  for (const value of raw) {
    if (typeof value !== 'string') continue;
    const host = value.trim().toLowerCase();
    if (!host || host.includes('/') || host.includes('@')) continue;
    result.add(host);
  }
  return [...result].sort();
}

export function normalizeVisibleText(value: string): string {
  return value.replace(/[\t\n\r\f\v ]+/g, ' ').trim();
}

export function hostIsAllowed(hostname: string, allowedHosts: readonly string[]): boolean {
  const host = hostname.toLowerCase();
  return allowedHosts.some((allowed) => allowed.toLowerCase() === host);
}

function isDefaultPort(url: URL): boolean {
  return url.port === '' || (url.protocol === 'http:' && url.port === '80') || (url.protocol === 'https:' && url.port === '443');
}

function makeTargetKey(url: URL, sameOrigin: boolean): string {
  return sameOrigin
    ? `same:${url.pathname}${url.search}${url.hash}`
    : `external:${url.protocol}//${url.host}${url.pathname}${url.search}${url.hash}`;
}

function validateDataUri(raw: string, kind: 'image' | 'audio' | 'download'): ResolvedUrl {
  if (kind === 'download') {
    if (!DATA_AUDIO_RE.test(raw)) {
      throw new FragmentPolicyError('invalid-url', '附件数据不是受支持的音频数据');
    }
  } else if (kind === 'image') {
    if (!DATA_IMAGE_RE.test(raw)) {
      throw new FragmentPolicyError('invalid-url', '内联图像数据不是受支持的位图数据');
    }
  } else if (!DATA_AUDIO_RE.test(raw)) {
    throw new FragmentPolicyError('invalid-url', '内联音频数据格式不受支持');
  }

  if (raw.length > 768 * 1024) {
    throw new FragmentPolicyError('invalid-url', '内联数据超过大小上限');
  }
  return {
    href: raw,
    targetKey: raw,
    url: null,
    dataUri: true,
    protocolRelative: false,
    sameOrigin: true,
  };
}

export function resolveSafeUrl(
  rawValue: string,
  baseHref: string,
  allowedHosts: readonly string[],
  kind: 'navigation' | 'download' | 'image' | 'audio',
): ResolvedUrl {
  const raw = rawValue.trim();
  if (!raw || raw === '#') {
    throw new FragmentPolicyError('outside-navigation', '空地址会跳回页面顶部');
  }
  if (/[\u0000-\u001f\u007f]/.test(raw) || raw.includes('\\')) {
    throw new FragmentPolicyError('invalid-url', '地址包含控制字符或反斜线');
  }
  if (raw.startsWith('#')) {
    throw new FragmentPolicyError('outside-navigation', '片段内锚点必须指向本片段中存在的标识');
  }
  if (/^data:/i.test(raw)) {
    if (kind === 'navigation') {
      throw new FragmentPolicyError('invalid-url', '普通链接不得使用 data 地址');
    }
    return validateDataUri(raw, kind === 'download' ? 'download' : kind);
  }
  if (!SCHEME_RE.test(raw) && !raw.startsWith('//')) {
    // Relative URLs are intentionally resolved against the stable page base, not the current route.
  }

  let url: URL;
  try {
    url = new URL(raw, baseHref);
  } catch {
    throw new FragmentPolicyError('invalid-url', '地址无法解析');
  }

  if (url.protocol !== 'http:' && url.protocol !== 'https:') {
    throw new FragmentPolicyError('invalid-url', '只允许 HTTP(S)、相对地址或受支持的内联图像/音频');
  }
  if (url.username || url.password) {
    throw new FragmentPolicyError('external-host', '地址不得携带用户信息');
  }
  const base = new URL(baseHref);
  const sameOrigin = url.origin === base.origin;
  if (!sameOrigin && !isDefaultPort(url)) {
    throw new FragmentPolicyError('external-host', '外部地址不得使用非标准端口');
  }
  if (!sameOrigin && !hostIsAllowed(url.hostname, allowedHosts)) {
    throw new FragmentPolicyError('external-host', `主机 ${url.hostname} 不在显示与下载允许清单中`);
  }

  return {
    href: url.href,
    targetKey: makeTargetKey(url, sameOrigin),
    url,
    dataUri: false,
    protocolRelative: raw.startsWith('//'),
    sameOrigin,
  };
}

export function formatResolvedUrl(resolved: ResolvedUrl, portable: boolean): string {
  if (resolved.dataUri) return resolved.href;
  const url = resolved.url;
  if (!url) return resolved.href;
  if (resolved.sameOrigin) {
    const path = `${url.pathname}${url.search}${url.hash}`;
    return portable ? path : url.href;
  }
  if (resolved.protocolRelative && portable) {
    return `//${url.host}${url.pathname}${url.search}${url.hash}`;
  }
  return url.href;
}

export function declarationTargetKey(
  rawValue: string,
  baseHref: string,
  allowedHosts: readonly string[],
): string {
  const resolved = resolveSafeUrl(rawValue, baseHref, allowedHosts, 'download');
  return resolved.targetKey;
}

export function isPageLikeTarget(resolved: ResolvedUrl): boolean {
  if (!resolved.url || !resolved.sameOrigin) return false;
  const path = resolved.url.pathname.replace(/\/+$/, '') || '/';
  return path === '/' || path === '/share' || path === '/preview';
}

export function isAudioTarget(resolved: ResolvedUrl): boolean {
  if (resolved.dataUri) return /^data:audio\//i.test(resolved.href);
  const path = (resolved.url?.pathname ?? '').toLowerCase();
  return /\.(?:wav|mp3|m4a|aac|ogg|oga|flac|opus|webm)$/.test(path);
}

const ALLOWED_CSS_PROPERTIES = new Set([
  'color',
  'background-color',
  'font-weight',
  'font-style',
  'font-size',
  'font-family',
  'line-height',
  'letter-spacing',
  'text-align',
  'text-decoration',
  'text-transform',
  'vertical-align',
  'white-space',
  'margin',
  'margin-top',
  'margin-right',
  'margin-bottom',
  'margin-left',
  'padding',
  'padding-top',
  'padding-right',
  'padding-bottom',
  'padding-left',
  'border',
  'border-top',
  'border-right',
  'border-bottom',
  'border-left',
  'border-color',
  'border-radius',
  'width',
  'max-width',
  'height',
  'max-height',
  'display',
]);

const FORBIDDEN_CSS_VALUE_RE = /(?:url\s*\(|@|expression\s*\(|javascript:|vbscript:|var\s*\(|env\s*\(|behavior\s*:|-moz-binding|<\/?)/i;

export function sanitizeInlineStyle(raw: string): string {
  const declarations: string[] = [];
  for (const chunk of raw.split(';')) {
    const text = chunk.trim();
    if (!text) continue;
    const colon = text.indexOf(':');
    if (colon <= 0) throw new FragmentPolicyError('unsafe-style', '行内样式包含无法识别的声明');
    const property = text.slice(0, colon).trim().toLowerCase();
    const value = text.slice(colon + 1).trim();
    if (!ALLOWED_CSS_PROPERTIES.has(property) || !value || FORBIDDEN_CSS_VALUE_RE.test(value)) {
      throw new FragmentPolicyError('unsafe-style', '行内样式包含不允许的声明');
    }
    if (/!important/i.test(value) || /[{}]/.test(value)) {
      throw new FragmentPolicyError('unsafe-style', '行内样式包含不允许的修饰');
    }
    declarations.push(`${property}: ${value}`);
  }
  return declarations.join('; ');
}

export function validateSvgPaintValue(value: string): void {
  if (!/url\s*\(/i.test(value)) return;
  if (!/^url\(\s*#[A-Za-z_][\w:.-]*\s*\)$/.test(value.trim())) {
    throw new FragmentPolicyError('external-host', 'SVG 绘制引用必须是本片段内的标识');
  }
}
