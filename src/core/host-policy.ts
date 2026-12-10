import type { IconDecision } from './types.js';

/**
 * 图标外链主机策略：白名单以主机“精确匹配”为唯一边界。
 * - 仅接受 http/https（协议相对地址按 https 解析）；
 * - 主机名小写后与白名单条目全等（子域、近似拼写、尾随点均不匹配）；
 * - 带用户信息（userinfo）一律拒绝；
 * - 显式非默认端口一律拒绝（80/443 为协议默认端口，视为标准端口）。
 * 该模块是安全边界的一部分，语料标注与浏览器渲染共用同一实现。
 */

export interface HostDecision {
  decision: IconDecision;
  host: string | null;
  reason: string;
}

const DEFAULT_PORTS: Record<string, string> = { http: '80', https: '443' };

export function normalizeWhitelistHosts(hosts: readonly string[]): ReadonlySet<string> {
  const set = new Set<string>();
  for (const raw of hosts) {
    const host = raw.trim().toLowerCase();
    if (host) set.add(host);
  }
  return set;
}

/** 接受数组或现成集合，统一收敛为小写精确主机集合。 */
export function coerceWhitelist(hosts: readonly string[] | ReadonlySet<string>): ReadonlySet<string> {
  if (Array.isArray(hosts)) return normalizeWhitelistHosts(hosts);
  return normalizeWhitelistHosts([...hosts]);
}

/** 解析图标地址；无法解析或协议不受支持时返回 null。 */
export function parseIconUrl(rawUrl: string): URL | null {
  const trimmed = rawUrl.trim();
  if (!trimmed) return null;
  try {
    if (trimmed.startsWith('//')) {
      return new URL(`https:${trimmed}`);
    }
    return new URL(trimmed);
  } catch {
    return null;
  }
}

export function decideIconHost(
  rawUrl: string,
  whitelist: ReadonlySet<string> | readonly string[],
): HostDecision {
  const allowed = coerceWhitelist(whitelist);
  const url = parseIconUrl(rawUrl);
  if (!url) {
    return { decision: 'placeholder', host: null, reason: '地址无法解析或缺少 http/https 协议' };
  }
  if (url.protocol !== 'http:' && url.protocol !== 'https:') {
    return { decision: 'placeholder', host: url.hostname || null, reason: `不支持的协议 ${url.protocol}` };
  }
  if (url.username !== '' || url.password !== '') {
    return { decision: 'placeholder', host: url.hostname, reason: '地址携带用户信息，按白名单外处理' };
  }
  const explicitPort = url.port;
  if (explicitPort !== '' && explicitPort !== DEFAULT_PORTS[url.protocol]) {
    return { decision: 'placeholder', host: url.hostname, reason: `非标准端口 ${explicitPort}，按白名单外处理` };
  }
  const host = url.hostname.toLowerCase();
  if (!allowed.has(host)) {
    return { decision: 'placeholder', host, reason: `主机 ${host || '(空)'} 未在白名单中精确匹配` };
  }
  return { decision: 'show', host, reason: '主机与白名单精确匹配且无用户信息/非标准端口' };
}

/** 链接 href 的安全校验：只允许 http(s)、mailto 与站内相对引用。 */
export function isSafeLinkHref(rawHref: string): boolean {
  const href = rawHref.trim();
  if (!href) return false;
  if (href.startsWith('#') || href.startsWith('/') || href.startsWith('./') || href.startsWith('../')) {
    // 协议相对地址 //host 会被下面的 URL 分支当作外部地址处理。
    if (href.startsWith('//')) return false;
    return true;
  }
  if (/^[a-z][a-z0-9+.-]*:/i.test(href)) {
    return /^https?:/i.test(href) || /^mailto:/i.test(href);
  }
  // 其余视为相对路径。
  return true;
}
