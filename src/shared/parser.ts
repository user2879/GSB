import { tokenize, isVoidTag, type Token } from './tokenizer';
import { parseTag, type ParsedAttribute } from './tag-parser';
import { escapeText, escapeAttr } from './entities';

const SVG_NS = 'http://www.w3.org/2000/svg';
const MATH_NS = 'http://www.w3.org/1998/Math/MathML';

const HTML_TAGS = new Set([
  'p', 'div', 'span', 'section', 'article', 'header', 'footer', 'h1', 'h2', 'h3',
  'h4', 'h5', 'h6', 'ul', 'ol', 'li', 'dl', 'dt', 'dd', 'a', 'em', 'strong', 'b',
  'i', 'u', 'small', 'sub', 'sup', 'mark', 'blockquote', 'q', 'cite', 'code', 'pre',
  'figure', 'figcaption', 'img', 'picture', 'source', 'br', 'hr', 'table', 'thead',
  'tbody', 'tfoot', 'tr', 'td', 'th', 'caption', 'colgroup', 'col', 'time', 'abbr',
  'address', 'details', 'summary',
]);

const SVG_TAGS = new Set([
  'svg', 'g', 'path', 'rect', 'circle', 'ellipse', 'line', 'polyline', 'polygon',
  'text', 'tspan', 'title', 'desc', 'defs', 'use', 'lineargradient', 'radialgradient',
  'stop', 'clippath', 'mask', 'pattern', 'image', 'symbol', 'switch', 'marker',
  'view', 'filter', 'fegaussianblur', 'femerge', 'femergenode', 'animate',
  'animatetransform', 'set',
]);

const MATH_TAGS = new Set([
  'math', 'mi', 'mn', 'mo', 'ms', 'mtext', 'mspace', 'mrow', 'mfrac', 'msqrt',
  'mroot', 'msup', 'msub', 'msubsup', 'munder', 'mover', 'munderover', 'mtable',
  'mtr', 'mtd', 'mstyle', 'semantics', 'annotation', 'menclose', 'mfenced', 'mpadded',
  'mphantom', 'merror', 'maction',
]);

const GLOBAL_ATTRS = new Set(['class', 'id', 'title', 'lang', 'dir', 'role']);
const SVG_ATTRS = new Set([
  'viewbox', 'width', 'height', 'x', 'y', 'cx', 'cy', 'r', 'rx', 'ry', 'x1', 'x2',
  'y1', 'y2', 'd', 'fill', 'stroke', 'stroke-width', 'stroke-linecap',
  'stroke-linejoin', 'points', 'transform', 'preserveaspectratio', 'xmlns',
  'gradientunits', 'gradienttransform', 'offset', 'stop-color', 'stop-opacity',
  'opacity', 'fill-opacity', 'stroke-opacity', 'text-anchor', 'font-size',
  'font-family', 'font-weight', 'textlength', 'clippathunits', 'href', 'xlinkhref',
  'patternunits', 'markerwidth', 'markerheight', 'refx', 'refy', 'orient', 'type',
  'values', 'attributename', 'begin', 'dur', 'repeatcount', 'from', 'to',
]);
const MATH_ATTRS = new Set([
  'display', 'class', 'mathvariant', 'fence', 'separators', 'notation', 'stretchy',
  'lspace', 'rspace', 'columnalign', 'rowalign', 'columnspan', 'rowspan', 'width',
  'height', 'depth', 'linethickness', 'accent', 'accentunder', 'movablelimits',
  'encoding', 'src', 'id', 'style',
]);
const URL_ATTRS = new Set(['href', 'src', 'xlink:href']);
const SVG_CONTAINER = new Set([
  'svg', 'g', 'text', 'tspan', 'title', 'desc', 'defs', 'a', 'switch', 'marker',
  'mask', 'clippath', 'pattern', 'symbol',
]);
const MATH_CONTAINER = new Set([
  'math', 'mrow', 'mfrac', 'msqrt', 'mroot', 'msup', 'msub', 'msubsup', 'munder',
  'mover', 'munderover', 'mtable', 'mtr', 'mtd', 'mstyle', 'semantics', 'menclose',
  'mfenced', 'mpadded', 'mphantom', 'merror', 'maction', 'mi', 'mn', 'mo', 'ms',
  'mtext', 'annotation',
]);
const UNSAFE_TAGS = new Set(['script', 'style', 'iframe', 'object', 'embed', 'link', 'meta']);

export interface ImageCheck {
  allowed: boolean;
  reason?: string;
}
export interface ParseOptions {
  isAllowedImage: (url: string) => ImageCheck;
  rewriteImage?: (url: string) => string | null;
}

export interface SemanticFeature {
  kind: 'svg' | 'math';
  ok: boolean;
  detail?: string;
}

export interface ParseResult {
  html: string;
  autoClosed: number;
  attributeRepairs: number;
  entityAmbiguous: number;
  droppedTags: number;
  unknownNamespaces: number;
  features: SemanticFeature[];
  rejectedImages: { url: string; reason: string }[];
  unsafe: boolean;
}

type Ns = 'html' | 'svg' | 'math' | 'unknown';

interface Frame {
  tag: string;
  ns: Ns;
  prefixMap: Map<string, string>;
  featureRoot: 'svg' | 'math' | null;
}

export function buildSafeHtml(input: string, opts: ParseOptions): ParseResult {
  const tokens: Token[] = tokenize(input);
  const result: ParseResult = {
    html: '',
    autoClosed: 0,
    attributeRepairs: 0,
    entityAmbiguous: 0,
    droppedTags: 0,
    unknownNamespaces: 0,
    features: [],
    rejectedImages: [],
    unsafe: false,
  };
  const stack: Frame[] = [];
  let out = '';

  const current = (): Frame | undefined => stack[stack.length - 1];

  const resolvePrefix = (prefix: string): string | undefined => {
    for (let k = stack.length - 1; k >= 0; k--) {
      const uri = stack[k].prefixMap.get(prefix);
      if (uri !== undefined) return uri;
    }
    return undefined;
  };

  for (const token of tokens) {
    if (token.type === 'comment') continue;
    if (token.type === 'text') {
      out += escapeText(token.value);
      continue;
    }
    if (token.type === 'close') {
      const parsed = parseTag(token.raw);
      const lower = (parsed.name.includes(':') ? parsed.name.split(':').pop()! : parsed.name).toLowerCase();
      for (let k = stack.length - 1; k >= 0; k--) {
        if (stack[k].tag === lower) {
          while (stack.length > k) {
            const popped = stack.pop()!;
            if (popped.featureRoot) {
              const ok = popped.tag === popped.featureRoot;
              result.features.push({ kind: popped.featureRoot, ok });
            }
            out += `</${popped.tag}>`;
            if (stack.length > k) result.autoClosed += 1;
          }
          break;
        }
      }
      continue;
    }

    const tag = parseTag(token.raw);
    if (tag.repaired) result.attributeRepairs += 1;
    tag.attrs.forEach((a) => {
      if (a.repaired) result.attributeRepairs += 1;
    });

    const qName = tag.name;
    const colon = qName.indexOf(':');
    const prefix = colon > 0 ? qName.slice(0, colon) : '';
    const local = (colon > 0 ? qName.slice(colon + 1) : qName).toLowerCase();

    const newMap = new Map<string, string>();
    for (const attr of tag.attrs) {
      if (attr.name === 'xmlns') newMap.set('', attr.value);
      else if (attr.name.startsWith('xmlns:')) newMap.set(attr.name.slice(6), attr.value);
    }

    const parent = current();
    let ns: Ns = 'html';
    if (local === 'svg') ns = 'svg';
    else if (local === 'math') ns = 'math';
    else if (parent?.ns === 'svg') ns = 'svg';
    else if (parent?.ns === 'math') ns = 'math';

    if (!prefix && (parent?.ns === 'svg' || parent?.ns === 'math') && HTML_TAGS.has(local)) {
      while (stack.length) {
        const popped = stack.pop()!;
        if (popped.featureRoot) {
          result.features.push({
            kind: popped.featureRoot,
            ok: false,
            detail: 'root element closed by html boundary',
          });
        }
        out += `</${popped.tag}>`;
        result.autoClosed += 1;
        if (popped.featureRoot) break;
      }
    }

    if (prefix) {
      const uri = newMap.get(prefix) ?? resolvePrefix(prefix);
      if (uri === SVG_NS) ns = 'svg';
      else if (uri === MATH_NS) ns = 'math';
      else if (uri !== undefined) {
        ns = 'unknown';
        result.unknownNamespaces += 1;
      } else if (SVG_TAGS.has(local)) ns = 'svg';
      else if (MATH_TAGS.has(local)) ns = 'math';
      else {
        ns = 'unknown';
        result.unknownNamespaces += 1;
      }
    }

    const known =
      ns === 'svg' ? SVG_TAGS.has(local) :
      ns === 'math' ? MATH_TAGS.has(local) :
      ns === 'unknown' ? false :
      HTML_TAGS.has(local);

    if (!known || ns === 'unknown') {
      result.droppedTags += 1;
      continue;
    }
    if (UNSAFE_TAGS.has(local)) {
      result.unsafe = true;
      result.droppedTags += 1;
      continue;
    }

    const attrHtml = renderAttributes(local, ns, tag.attrs, opts, result);

    const selfClose =
      tag.selfClosing ||
      isVoidTag(local) ||
      (ns === 'svg' && !SVG_CONTAINER.has(local)) ||
      (ns === 'math' && !MATH_CONTAINER.has(local));

    const featureRoot: 'svg' | 'math' | null =
      local === 'svg' ? 'svg' : local === 'math' ? 'math' : null;

    if (selfClose) {
      out += `<${local}${attrHtml}/>`;
      if (featureRoot) result.features.push({ kind: featureRoot, ok: true });
    } else {
      out += `<${local}${attrHtml}>`;
      stack.push({ tag: local, ns, prefixMap: newMap, featureRoot });
    }
  }

  while (stack.length) {
    const popped = stack.pop()!;
    if (popped.featureRoot) {
      result.features.push({
        kind: popped.featureRoot,
        ok: false,
        detail: 'root element closed by auto-recovery',
      });
    }
    out += `</${popped.tag}>`;
    result.autoClosed += 1;
  }

  return { ...result, html: out };
}

function renderAttributes(
  local: string,
  ns: Ns,
  attrs: ParsedAttribute[],
  opts: ParseOptions,
  result: ParseResult,
): string {
  let out = '';
  const seen = new Set<string>();
  for (const attr of attrs) {
    const rawName = attr.name;
    if (rawName === 'xmlns' || rawName.startsWith('xmlns:')) continue;
    let name = rawName.toLowerCase();
    if (name.startsWith('xlink:')) name = 'xlink' + name.slice(6);
    if (seen.has(name)) continue;
    const isUrl = URL_ATTRS.has(rawName) || URL_ATTRS.has(name);
    if (isUrl) {
      const check = opts.isAllowedImage(attr.value);
      if (!check.allowed) {
        result.rejectedImages.push({ url: attr.value, reason: check.reason ?? 'blocked' });
        continue;
      }
      const rewritten = opts.rewriteImage ? opts.rewriteImage(attr.value) : null;
      seen.add(name);
      out += ` ${name}="${escapeAttr(rewritten ?? attr.value)}"`;
      continue;
    }
    if (name.startsWith('on')) {
      result.unsafe = true;
      continue;
    }
    const allowed =
      ns === 'svg' ? SVG_ATTRS.has(name) || GLOBAL_ATTRS.has(name) :
      ns === 'math' ? MATH_ATTRS.has(name) || GLOBAL_ATTRS.has(name) :
      GLOBAL_ATTRS.has(name) ||
      (local === 'a' && name === 'href') ||
      (local === 'img' && ['src', 'alt', 'width', 'height', 'loading', 'srcset'].includes(name)) ||
      (local === 'source' && ['srcset', 'media', 'type', 'sizes'].includes(name)) ||
      (((local === 'td' || local === 'th') && ['colspan', 'rowspan'].includes(name))) ||
      name === 'style';
    if (!allowed) continue;
    if (name === 'style' && /expression|javascript:|behavior|@import/i.test(attr.value)) {
      result.unsafe = true;
      continue;
    }
    seen.add(name);
    out += ` ${name}="${escapeAttr(attr.value)}"`;
  }
  return out;
}
