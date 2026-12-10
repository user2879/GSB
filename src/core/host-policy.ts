import type { HostPolicy } from './types';

export interface UrlCheck {
  ok: boolean;
  url: URL | null;
  reason: string;
}

function normalizeAllowedHost(value: string): string {
  const trimmed = value.trim().toLowerCase();
  if (!trimmed) return '';
  try {
    const parsed = new URL(trimmed.includes('://') ? trimmed : `https://${trimmed}`);
    return parsed.host.toLowerCase();
  } catch {
    return trimmed;
  }
}

function hostMatches(url: URL, allowedHosts: string[]): boolean {
  const host = url.host.toLowerCase();
  const hostname = url.hostname.toLowerCase();
  return allowedHosts.some((entry) => {
    const allowed = normalizeAllowedHost(entry);
    return allowed === host || allowed === hostname;
  });
}

export function resolveTarget(rawTarget: string, baseHref: string): URL | null {
  try {
    return new URL(rawTarget, baseHref);
  } catch {
    return null;
  }
}

export function validateRegistryTarget(rawTarget: string, baseHref: string, policy: HostPolicy): UrlCheck {
  const target = resolveTarget(rawTarget, baseHref);
  if (!target) return { ok: false, url: null, reason: '登记入口地址无法解析。' };
  if (!['http:', 'https:'].includes(target.protocol)) {
    return { ok: false, url: target, reason: '登记入口只接受 HTTP 或 HTTPS 地址。' };
  }
  if (target.username || target.password) {
    return { ok: false, url: target, reason: '登记入口地址不能携带用户信息。' };
  }

  const base = resolveTarget(baseHref, baseHref);
  if (policy.registry.allowSameOrigin && base && target.origin === base.origin) {
    return { ok: true, url: target, reason: '' };
  }
  if (hostMatches(target, policy.registry.hosts)) {
    return { ok: true, url: target, reason: '' };
  }
  return { ok: false, url: target, reason: '登记入口主机不在允许的来源登记主机清单内。' };
}

export function validateSourceUrl(rawValue: string, policy: HostPolicy): UrlCheck {
  if (!rawValue) return { ok: false, url: null, reason: '影像来源地址为空。' };
  if (rawValue.trim() !== rawValue) return { ok: false, url: null, reason: '影像来源地址含首尾空白，未按原值接受。' };
  if (/^[a-z][a-z0-9+.-]*:/i.test(rawValue) && !/^https?:\/\//.test(rawValue)) {
    return { ok: false, url: null, reason: '影像来源包含异常协议写法，未提交。' };
  }
  if (!/^[a-z][a-z0-9+.-]*:\/\//i.test(rawValue)) {
    return { ok: false, url: null, reason: '影像来源必须是带协议的绝对地址，相对路径不被接受。' };
  }

  let url: URL;
  try {
    url = new URL(rawValue);
  } catch {
    return { ok: false, url: null, reason: '影像来源地址格式异常，未提交。' };
  }
  if (!policy.sources.protocols.includes(url.protocol)) {
    return { ok: false, url, reason: `影像来源协议 ${url.protocol} 不在允许清单内。` };
  }
  if (url.username || url.password) {
    return { ok: false, url, reason: '影像来源地址不能携带用户信息。' };
  }
  if (!hostMatches(url, policy.sources.hosts)) {
    return { ok: false, url, reason: `影像来源主机 ${url.host} 不在允许清单内。` };
  }
  return { ok: true, url, reason: '' };
}

export function validateSourceValues(values: string[], policy: HostPolicy): string[] {
  return values.flatMap((value, index) => {
    const result = validateSourceUrl(value, policy);
    return result.ok ? [] : [`第 ${index + 1} 个影像来源：${result.reason}`];
  });
}
