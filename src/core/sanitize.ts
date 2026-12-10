import { decideUrl } from './host-policy.js';
import { interpolateTemplate } from './template.js';
import type {
  HostAllowlist,
  IRElement,
  IRNode,
  SanitizeOptions,
  SanitizeResult,
  SanitizeStats,
} from './types.js';

const ALLOWED_TAGS = new Set([
  'a', 'abbr', 'address', 'article', 'aside', 'b', 'bdi', 'bdo', 'blockquote', 'br',
  'caption', 'cite', 'code', 'col', 'colgroup', 'dd', 'del', 'dfn', 'div', 'dl', 'dt',
  'em', 'figcaption', 'figure', 'footer', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'header',
  'hr', 'i', 'img', 'ins', 'kbd', 'li', 'main', 'mark', 'nav', 'ol', 'p', 'pre', 'q',
  'rp', 'rt', 'ruby', 's', 'samp', 'section', 'small', 'span', 'strong', 'sub', 'sup',
  'table', 'tbody', 'td', 'tfoot', 'th', 'thead', 'time', 'tr', 'u', 'ul', 'var', 'wbr',
]);

const DROP_WITH_CONTENT = new Set([
  'applet', 'audio', 'base', 'canvas', 'embed', 'frame', 'frameset', 'head', 'html',
  'iframe', 'link', 'math', 'meta', 'noscript', 'object', 'param', 'script', 'source',
  'style', 'svg', 'template', 'title', 'track', 'video', 'xmp', 'plaintext',
]);

const URL_ATTRIBUTES = new Set(['href', 'src']);
const GLOBAL_ATTRIBUTES = new Set(['class', 'dir', 'id', 'lang', 'role', 'title']);
const EMPHASIS_TAGS = new Set(['b', 'cite', 'code', 'del', 'dfn', 'em', 'i', 'ins', 'kbd', 'mark', 'q', 's', 'samp', 'small', 'strong', 'sub', 'sup', 'u', 'var']);

const TAG_ATTRIBUTES: Readonly<Record<string, ReadonlySet<string>>> = {
  a: new Set(['href', 'hreflang', 'referrerpolicy', 'rel', 'target', 'type']),
  blockquote: new Set([]),
  col: new Set(['span', 'width']),
  colgroup: new Set(['span', 'width']),
  del: new Set(['datetime']),
  img: new Set(['alt', 'crossorigin', 'decoding', 'height', 'loading', 'referrerpolicy', 'src', 'width']),
  ins: new Set(['datetime']),
  li: new Set(['value']),
  ol: new Set(['reversed', 'start', 'type']),
  q: new Set([]),
  td: new Set(['colspan', 'headers', 'rowspan', 'scope']),
  th: new Set(['abbr', 'colspan', 'headers', 'rowspan', 'scope']),
  time: new Set(['datetime']),
};

function createStats(): SanitizeStats {
  return {
    textNodes: 0,
    elements: 0,
    attributes: 0,
    lists: 0,
    listItems: 0,
    tables: 0,
    tableCells: 0,
    emphasis: 0,
    removedElements: 0,
    removedAttributes: 0,
    removedUrls: 0,
  };
}

function isSafeToken(value: string, maxLength = 80): boolean {
  return value.length > 0 && value.length <= maxLength && /^[A-Za-z0-9_:-]+(?:\s+[A-Za-z0-9_:-]+)*$/.test(value);
}

function sanitizeInteger(value: string, min: number, max: number): string | null {
  if (!/^\d+$/.test(value)) return null;
  const parsed = Number(value);
  if (!Number.isSafeInteger(parsed) || parsed < min || parsed > max) return null;
  return String(parsed);
}

function sanitizeAttribute(
  tag: string,
  rawName: string,
  value: string,
  allowlist: HostAllowlist,
  baseUrl: string | undefined,
  stats: SanitizeStats,
): string | null {
  const name = rawName.toLowerCase();
  if (name.startsWith('on') || name === 'style' || name === 'srcdoc' || name === 'srcset') {
    stats.removedAttributes += 1;
    return null;
  }

  const tagAttributes = TAG_ATTRIBUTES[tag];
  const globalAllowed = GLOBAL_ATTRIBUTES.has(name) || name.startsWith('aria-') || name.startsWith('data-');
  if (!globalAllowed && !tagAttributes?.has(name)) {
    stats.removedAttributes += 1;
    return null;
  }

  if (URL_ATTRIBUTES.has(name)) {
    const kind = name === 'src' ? 'image' : 'link';
    const decision = decideUrl(value, kind, allowlist, baseUrl);
    if (!decision.allowed || !decision.value) {
      stats.removedUrls += 1;
      return null;
    }
    return decision.value;
  }

  if (name === 'dir') {
    if (!/^(ltr|rtl|auto)$/i.test(value)) return null;
    return value.toLowerCase();
  }
  if (name === 'lang') {
    return /^[A-Za-z]{1,8}(?:-[A-Za-z0-9]{1,8})*$/.test(value) ? value : null;
  }
  if (name === 'role' || name === 'rel' || name === 'headers') {
    return isSafeToken(value) ? value : null;
  }
  if (name.startsWith('aria-')) {
    return value.length <= 32768 && !/[\u0000-\u001f\u007f]/.test(value) ? value : null;
  }
  if (name === 'target') {
    return /^_(?:blank|self|parent|top)$/i.test(value) ? value.toLowerCase() : null;
  }
  if (name === 'loading') {
    return /^(?:eager|lazy)$/i.test(value) ? value.toLowerCase() : null;
  }
  if (name === 'decoding') {
    return /^(?:sync|async|auto)$/i.test(value) ? value.toLowerCase() : null;
  }
  if (name === 'referrerpolicy') {
    return /^(?:no-referrer|no-referrer-when-downgrade|origin|origin-when-cross-origin|same-origin|strict-origin|strict-origin-when-cross-origin|unsafe-url)$/i.test(value)
      ? value.toLowerCase()
      : null;
  }
  if (name === 'crossorigin') {
    return /^(?:anonymous|use-credentials)$/i.test(value) ? value.toLowerCase() : null;
  }
  if (name === 'scope') {
    return /^(?:row|col|rowgroup|colgroup)$/i.test(value) ? value.toLowerCase() : null;
  }
  if (name === 'colspan' || name === 'rowspan' || name === 'span' || name === 'value' || name === 'start') {
    return sanitizeInteger(value, 0, 1000);
  }
  if (name === 'width' || name === 'height') {
    return sanitizeInteger(value, 0, 4096);
  }
  if (name === 'hreflang' || name === 'type') {
    return /^[A-Za-z0-9+./_-]{1,80}$/.test(value) ? value : null;
  }
  if (name === 'datetime') {
    return value.length <= 80 && !/[\u0000-\u001f\u007f]/.test(value) ? value : null;
  }
  if (name === 'reversed') return value === '' || /^(?:reversed|true)$/i.test(value) ? '' : null;
  if (name === 'id') return value.length <= 256 && !/[\u0000-\u001f\u007f]/.test(value) ? value : null;
  if (name === 'class' || name === 'title' || name === 'alt' || name === 'abbr' || name.startsWith('data-')) {
    return value.length <= 32768 ? value : null;
  }

  return value.length <= 32768 && !/[\u0000-\u001f\u007f]/.test(value) ? value : null;
}

function sanitizeAttributes(
  element: Element,
  tag: string,
  allowlist: HostAllowlist,
  baseUrl: string | undefined,
  stats: SanitizeStats,
): Array<readonly [string, string]> {
  const entries: Array<readonly [string, string]> = [];
  const seen = new Set<string>();
  for (const attribute of Array.from(element.attributes)) {
    const name = attribute.name.toLowerCase();
    if (seen.has(name)) continue;
    seen.add(name);
    const value = sanitizeAttribute(tag, name, attribute.value, allowlist, baseUrl, stats);
    if (value === null) continue;
    entries.push([name, value] as const);
  }
  stats.attributes += entries.length;
  return entries;
}

function sanitizeChildren(
  parent: Node,
  allowlist: HostAllowlist,
  baseUrl: string | undefined,
  stats: SanitizeStats,
): IRNode[] {
  const nodes: IRNode[] = [];
  for (const child of Array.from(parent.childNodes)) {
    if (child.nodeType === 3) {
      stats.textNodes += 1;
      nodes.push({ kind: 'text', value: (child as Text).data });
      continue;
    }
    if (child.nodeType !== 1) continue;

    const element = child as Element;
    const tag = element.localName.toLowerCase();
    if (DROP_WITH_CONTENT.has(tag)) {
      stats.removedElements += 1;
      continue;
    }

    const children = sanitizeChildren(element, allowlist, baseUrl, stats);
    if (!ALLOWED_TAGS.has(tag)) {
      stats.removedElements += 1;
      nodes.push(...children);
      continue;
    }

    const attrs = sanitizeAttributes(element, tag, allowlist, baseUrl, stats);
    if (tag === 'img' && !attrs.some(([name]) => name === 'src')) {
      stats.removedElements += 1;
      continue;
    }

    if (tag === 'ul' || tag === 'ol') stats.lists += 1;
    else if (tag === 'li') stats.listItems += 1;
    else if (tag === 'table') stats.tables += 1;
    else if (tag === 'td' || tag === 'th') stats.tableCells += 1;
    else if (EMPHASIS_TAGS.has(tag)) stats.emphasis += 1;
    stats.elements += 1;

    const irElement: IRElement = { kind: 'element', tag, attrs, children };
    nodes.push(irElement);
  }
  return nodes;
}

function parseHtml(source: string): Document {
  if (typeof DOMParser === 'undefined') {
    throw new Error('DOMParser is unavailable in this runtime');
  }
  const parser = new DOMParser();
  return parser.parseFromString(`<!doctype html><body>${source}</body>`, 'text/html');
}

function removeRawBaseTags(source: string): string {
  return source.replace(/<base\b[^>]*>/gi, '');
}

function plainTextResult(value: string): SanitizeResult {
  const stats = createStats();
  if (value.length === 0) return { nodes: [], stats, expandedLength: 0 };
  stats.textNodes = 1;
  return { nodes: [{ kind: 'text', value }], stats, expandedLength: value.length };
}

/**
 * Expand placeholders, parse with the browser's HTML parser, then rebuild the
 * result as a deliberately small, script-free IR. The original parsed nodes
 * are never mounted. Event handlers, raw-text containers, CSS, embedded
 * content, non-allowlisted hosts and unusual protocols are rejected here.
 */
export function sanitizeConditionTemplate(
  template: string,
  values: Readonly<Record<string, unknown>>,
  options: SanitizeOptions,
): SanitizeResult {
  const maxLength = options.maxOutputLength ?? 4 * 1024 * 1024;
  const expanded = interpolateTemplate(template, values, options.maxPlaceholderDepth ?? 12);
  const bounded = expanded.length > maxLength ? expanded.slice(0, maxLength) : expanded;

  if (!bounded.includes('<') && !bounded.includes('&')) {
    return plainTextResult(bounded);
  }

  const documentNode = parseHtml(removeRawBaseTags(bounded));
  const stats = createStats();
  const nodes = sanitizeChildren(documentNode.body, options.allowlist, options.baseUrl, stats);
  return { nodes, stats, expandedLength: bounded.length };
}

export function sanitizeAndRender(
  template: string,
  values: Readonly<Record<string, unknown>>,
  options: SanitizeOptions,
  container: HTMLElement,
): SanitizeResult {
  const result = sanitizeConditionTemplate(template, values, options);
  container.replaceChildren();
  for (const node of result.nodes) {
    container.appendChild(createDomNode(node, container.ownerDocument));
  }
  return result;
}

export function createDomNode(node: IRNode, documentNode: Document): Node {
  if (node.kind === 'text') return documentNode.createTextNode(node.value);
  const element = documentNode.createElement(node.tag);
  for (const [name, value] of node.attrs) element.setAttribute(name, value);
  for (const child of node.children) element.appendChild(createDomNode(child, documentNode));
  return element;
}
