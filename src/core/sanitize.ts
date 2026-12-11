import {
  FragmentPolicyError,
  formatResolvedUrl,
  isAudioTarget,
  isPageLikeTarget,
  normalizeVisibleText,
  resolveSafeUrl,
  sanitizeInlineStyle,
  validateSvgPaintValue,
  type ResolvedUrl,
} from './policy';
import type { RejectCode, ResolvedAttachment, SanitizeOptions, SanitizeResult } from './types';

interface Purifier {
  sanitize(
    dirty: string,
    config: Record<string, unknown>,
    options?: Record<string, unknown>,
  ): string | DocumentFragment;
}

const ALLOWED_TAGS = [
  'a',
  'abbr',
  'article',
  'aside',
  'audio',
  'b',
  'blockquote',
  'br',
  'caption',
  'cite',
  'code',
  'dd',
  'del',
  'details',
  'div',
  'dl',
  'dt',
  'em',
  'figcaption',
  'figure',
  'footer',
  'h1',
  'h2',
  'h3',
  'h4',
  'h5',
  'h6',
  'header',
  'hr',
  'i',
  'img',
  'ins',
  'kbd',
  'li',
  'main',
  'mark',
  'nav',
  'ol',
  'p',
  'pre',
  'q',
  's',
  'samp',
  'section',
  'small',
  'source',
  'span',
  'strong',
  'sub',
  'sup',
  'table',
  'tbody',
  'td',
  'tfoot',
  'th',
  'thead',
  'time',
  'tr',
  'u',
  'ul',
  'var',
  'svg',
  'g',
  'path',
  'circle',
  'rect',
  'line',
  'polyline',
  'polygon',
  'text',
  'tspan',
  'defs',
  'lineargradient',
  'radialgradient',
  'stop',
  'clippath',
  'mask',
  'pattern',
  'title',
  'desc',
  'image',
  'use',
  'symbol',
] as const;

const DANGEROUS_TAGS = new Set([
  'applet',
  'area',
  'base',
  'button',
  'embed',
  'fencedframe',
  'form',
  'frame',
  'frameset',
  'foreignobject',
  'iframe',
  'input',
  'link',
  'map',
  'math',
  'meta',
  'object',
  'option',
  'optgroup',
  'portal',
  'script',
  'select',
  'style',
  'template',
  'textarea',
  'track',
  'video',
]);

const DANGEROUS_ATTRS = new Set([
  'action',
  'background',
  'dynsrc',
  'formaction',
  'lowsrc',
  'ping',
  'poster',
  'srcdoc',
  'srcset',
]);

const GLOBAL_ATTRS = new Set(['id', 'class', 'title', 'lang', 'dir', 'role', 'style']);

const TAG_ATTRS: Record<string, Set<string>> = {
  a: new Set(['href', 'target', 'download', 'rel', 'type', 'hreflang', 'referrerpolicy']),
  img: new Set(['src', 'alt', 'width', 'height', 'loading', 'decoding']),
  audio: new Set(['src', 'controls', 'preload', 'loop', 'muted']),
  source: new Set(['src', 'type']),
  table: new Set(['summary']),
  td: new Set(['colspan', 'rowspan', 'headers', 'scope']),
  th: new Set(['colspan', 'rowspan', 'headers', 'scope', 'abbr']),
  ol: new Set(['start', 'reversed', 'type']),
  li: new Set(['value']),
  time: new Set(['datetime']),
  svg: new Set([
    'viewbox',
    'preserveaspectratio',
    'width',
    'height',
    'xmlns',
    'focusable',
  ]),
  lineargradient: new Set(['x1', 'y1', 'x2', 'y2', 'gradientunits', 'gradienttransform']),
  radialgradient: new Set(['cx', 'cy', 'r', 'fx', 'fy', 'gradientunits', 'gradienttransform']),
  stop: new Set(['offset', 'stop-color', 'stop-opacity']),
  clippath: new Set(['clippathunits']),
  mask: new Set(['maskunits', 'x', 'y', 'width', 'height']),
  pattern: new Set(['patternunits', 'patterncontentunits', 'patterntransform', 'width', 'height', 'x', 'y']),
  image: new Set(['href', 'xlink:href', 'x', 'y', 'width', 'height', 'preserveaspectratio']),
  use: new Set(['href', 'xlink:href', 'x', 'y', 'width', 'height']),
  symbol: new Set(['viewbox', 'preserveaspectratio']),
};

const SVG_SHAPE_ATTRS = new Set([
  'd',
  'fill',
  'fill-rule',
  'clip-rule',
  'fill-opacity',
  'stroke',
  'stroke-width',
  'stroke-linecap',
  'stroke-linejoin',
  'stroke-dasharray',
  'stroke-dashoffset',
  'stroke-opacity',
  'opacity',
  'transform',
  'cx',
  'cy',
  'r',
  'rx',
  'ry',
  'x',
  'y',
  'x1',
  'y1',
  'x2',
  'y2',
  'points',
  'width',
  'height',
  'font-size',
  'font-family',
  'font-weight',
  'text-anchor',
  'dominant-baseline',
  'dx',
  'dy',
  'textlength',
  'lengthadjust',
  'clip-path',
  'mask',
]);

const SVG_PAINT_ATTRS = new Set([
  'fill',
  'stroke',
  'filter',
  'clip-path',
  'mask',
  'marker-start',
  'marker-mid',
  'marker-end',
]);

const INLINE_STRUCTURE_SELECTOR = 'strong, em, b, i, mark, u, s, code, kbd, samp, sub, sup, abbr';
const CAPTION_SELECTOR = 'figcaption, .caption, [data-caption], caption';

const REJECTION_LABELS: Record<RejectCode, string> = {
  script: '夹带可执行脚本或事件处理器',
  'event-handler': '夹带可执行脚本或事件处理器',
  'unsafe-embed': '包含可执行或可外联的嵌入内容',
  'external-host': '引用了显示与下载允许清单之外的主机',
  'outside-navigation': '包含会跳到当前谱页显示范围之外的导航目标',
  'unsafe-style': '行内样式可能发起外联或覆盖页面',
  'invalid-url': '包含无法安全解析的地址',
  'invalid-markup': '片段结构无法安全净化',
  'declaration-mismatch': '附件归属与分团声明不一致',
};

function rejection(code: RejectCode, detail: string): SanitizeResult {
  return {
    accepted: false,
    code,
    detail,
    html: '',
    visibleText: '',
    caption: '',
    voices: [],
    attachments: [],
    linkTexts: [],
    attachmentNames: [],
    inlineStructureCount: 0,
    voiceMarkerCount: 0,
    remarks: [],
  };
}

export function rejectionLabel(code: RejectCode): string {
  return REJECTION_LABELS[code];
}

function attributeName(attribute: Attr): string {
  return attribute.name.toLowerCase();
}

function textOf(element: Element): string {
  return normalizeVisibleText(element.textContent ?? '');
}

function relHasEnclosure(element: Element): boolean {
  return (element.getAttribute('rel') ?? '').toLowerCase().split(/\s+/).includes('enclosure');
}

function looksLikeAttachment(element: Element, resolved: ResolvedUrl | null): boolean {
  if (element.hasAttribute('data-attachment') || element.hasAttribute('data-attachment-id')) return true;
  if (element.hasAttribute('download') || relHasEnclosure(element)) return true;
  if (resolved && isAudioTarget(resolved)) return true;
  const label = `${element.getAttribute('aria-label') ?? ''} ${textOf(element)}`;
  return /(?:范唱|音频|试听|下载)/u.test(label);
}

function getAttributeByEitherName(element: Element, name: string): Attr | null {
  return element.getAttributeNode(name) ?? element.getAttributeNode(`xlink:${name}`);
}

function isAllowedAttribute(tag: string, name: string): boolean {
  if (name.startsWith('data-') || name.startsWith('aria-')) return true;
  if (GLOBAL_ATTRS.has(name)) return true;
  if (TAG_ATTRS[tag]?.has(name)) return true;
  if (SVG_SHAPE_ATTRS.has(name)) return true;
  if (tag === 'svg' && (name === 'xmlns:xlink' || name === 'version')) return true;
  return false;
}

function collectIds(root: ParentNode): Map<string, string> {
  const ids = new Map<string, string>();
  root.querySelectorAll('[id]').forEach((element) => {
    const id = element.getAttribute('id')?.trim();
    if (id && !ids.has(id)) ids.set(id, id);
  });
  return ids;
}

function unwrap(element: Element): void {
  const parent = element.parentNode;
  if (!parent) return;
  while (element.firstChild) parent.insertBefore(element.firstChild, element);
  parent.removeChild(element);
}

function inspectFragment(fragment: DocumentFragment, options: SanitizeOptions): void {
  const ids = collectIds(fragment);
  const elements = [...fragment.querySelectorAll('*')];

  for (const element of elements) {
    const tag = element.localName.toLowerCase();
    if (DANGEROUS_TAGS.has(tag)) {
      throw new FragmentPolicyError(
        tag === 'script' || tag === 'style' ? 'script' : 'unsafe-embed',
        `不允许的标签：${tag}`,
      );
    }
    if (element.namespaceURI === 'http://www.w3.org/1998/Math/MathML') {
      throw new FragmentPolicyError('unsafe-embed', '不允许 MathML 内容');
    }

    for (const attribute of [...element.attributes]) {
      const name = attributeName(attribute);
      if (name.startsWith('on')) {
        throw new FragmentPolicyError('event-handler', '不允许事件处理器属性');
      }
      if (DANGEROUS_ATTRS.has(name)) {
        throw new FragmentPolicyError(
          name === 'srcset' || name === 'poster' ? 'external-host' : 'unsafe-embed',
          `不允许的属性：${name}`,
        );
      }
      if (name === 'autofocus') {
        element.removeAttributeNode(attribute);
        continue;
      }
      if (name === 'style') {
        const clean = sanitizeInlineStyle(attribute.value);
        if (clean) attribute.value = clean;
        else element.removeAttributeNode(attribute);
        continue;
      }

      if (SVG_PAINT_ATTRS.has(name)) validateSvgPaintValue(attribute.value);

      const isHref = name === 'href' || name === 'xlink:href';
      const isSrc = name === 'src';
      if (!isHref && !isSrc) continue;

      if (tag === 'a' && isHref) {
        const raw = attribute.value;
        let resolved: ResolvedUrl | null = null;
        if (raw.trim().startsWith('#')) {
          const target = raw.trim().slice(1);
          if (!target || !ids.has(target)) {
            throw new FragmentPolicyError('outside-navigation', '片段内锚点指向不存在的标识');
          }
        } else {
          const attachment = looksLikeAttachment(element, null);
          resolved = resolveSafeUrl(raw, options.baseHref, options.allowedHosts, attachment ? 'download' : 'navigation');
          if (attachment && isPageLikeTarget(resolved)) {
            throw new FragmentPolicyError('outside-navigation', '附件不得指向谱页本身');
          }
        }
        if (looksLikeAttachment(element, resolved)) element.setAttribute('data-attachment-candidate', '1');
        continue;
      }

      if (tag === 'img' && isSrc) {
        resolveSafeUrl(attribute.value, options.baseHref, options.allowedHosts, 'image');
        continue;
      }
      if (tag === 'audio' && isSrc) {
        resolveSafeUrl(attribute.value, options.baseHref, options.allowedHosts, 'audio');
        continue;
      }
      if (tag === 'source' && isSrc) {
        resolveSafeUrl(attribute.value, options.baseHref, options.allowedHosts, 'audio');
        continue;
      }
      if (tag === 'image' && isHref) {
        resolveSafeUrl(attribute.value, options.baseHref, options.allowedHosts, 'image');
        continue;
      }
      if (tag === 'use' && isHref) {
        const raw = attribute.value.trim();
        const target = raw.startsWith('#') ? raw.slice(1) : '';
        if (!target || !ids.has(target)) {
          throw new FragmentPolicyError('outside-navigation', 'SVG use 只能引用本片段内标识');
        }
      }
    }

    if (tag === 'a' && !element.hasAttribute('href') && !element.hasAttribute('xlink:href')) {
      if (element.hasAttribute('data-attachment-candidate')) {
        throw new FragmentPolicyError('outside-navigation', '附件入口缺少可用目标');
      }
      element.setAttribute('data-inert-anchor', '1');
    }
  }
}

function stripAttributes(fragment: DocumentFragment): void {
  for (const element of [...fragment.querySelectorAll('*')]) {
    const tag = element.localName.toLowerCase();
    for (const attribute of [...element.attributes]) {
      const name = attributeName(attribute);
      if (!isAllowedAttribute(tag, name)) element.removeAttributeNode(attribute);
    }
    if (tag === 'svg') {
      const xmlns = element.getAttribute('xmlns');
      if (xmlns && xmlns !== 'http://www.w3.org/2000/svg') element.removeAttribute('xmlns');
    }
    if (element.hasAttribute('data-inert-anchor')) {
      unwrap(element);
    }
  }
}

function normalizeUrlAttributes(
  fragment: DocumentFragment,
  options: SanitizeOptions,
): Map<string, string> {
  const idMap = new Map<string, string>();
  if (options.namespaceIds) {
    const fragmentToken = options.fragmentId.replace(/[^A-Za-z0-9_-]/g, '_');
    let counter = 0;
    for (const element of [...fragment.querySelectorAll('[id]')]) {
      const oldId = element.getAttribute('id')?.trim();
      if (!oldId) {
        element.removeAttribute('id');
        continue;
      }
      counter += 1;
      const newId = `f-${fragmentToken}-n-${counter}`;
      idMap.set(oldId, newId);
      element.setAttribute('id', newId);
    }
  } else {
    for (const element of [...fragment.querySelectorAll('[id]')]) {
      const oldId = element.getAttribute('id')?.trim();
      if (!oldId) element.removeAttribute('id');
      else if (!idMap.has(oldId)) idMap.set(oldId, oldId);
    }
  }

  for (const element of [...fragment.querySelectorAll('*')]) {
    const tag = element.localName.toLowerCase();
    const hrefAttr = getAttributeByEitherName(element, 'href');
    if (hrefAttr) {
      const raw = hrefAttr.value.trim();
      if (raw.startsWith('#')) {
        const target = raw.slice(1);
        const mapped = idMap.get(target);
        if (!mapped) {
          throw new FragmentPolicyError('outside-navigation', '片段内锚点指向不存在的标识');
        }
        hrefAttr.value = `#${mapped}`;
      } else if (tag === 'a') {
        const attachment = looksLikeAttachment(element, null);
        const resolved = resolveSafeUrl(
          raw,
          options.baseHref,
          options.allowedHosts,
          attachment ? 'download' : 'navigation',
        );
        if (attachment && isPageLikeTarget(resolved)) {
          throw new FragmentPolicyError('outside-navigation', '附件不得指向谱页本身');
        }
        hrefAttr.value = formatResolvedUrl(resolved, options.portable);
      } else if (tag === 'image') {
        const resolved = resolveSafeUrl(raw, options.baseHref, options.allowedHosts, 'image');
        hrefAttr.value = formatResolvedUrl(resolved, options.portable);
      } else if (tag === 'use') {
        const target = raw.startsWith('#') ? raw.slice(1) : '';
        const mapped = idMap.get(target);
        if (!mapped) {
          throw new FragmentPolicyError('outside-navigation', 'SVG use 只能引用本片段内标识');
        }
        hrefAttr.value = `#${mapped}`;
      }
    }

    const srcAttr = element.getAttributeNode('src');
    if (srcAttr) {
      const kind = tag === 'img' ? 'image' : 'audio';
      const resolved = resolveSafeUrl(srcAttr.value, options.baseHref, options.allowedHosts, kind);
      srcAttr.value = formatResolvedUrl(resolved, options.portable);
    }
  }
  return idMap;
}

function attachmentTargetForAnchor(
  element: Element,
  options: SanitizeOptions,
): { resolved: ResolvedUrl; formatted: string } | null {
  const href = getAttributeByEitherName(element, 'href');
  if (!href) return null;
  const raw = href.value.trim();
  if (raw.startsWith('#')) return null;
  const resolved = resolveSafeUrl(raw, options.baseHref, options.allowedHosts, 'download');
  return { resolved, formatted: formatResolvedUrl(resolved, options.portable) };
}

function attachmentTargetForAudio(
  element: Element,
  options: SanitizeOptions,
): { resolved: ResolvedUrl; formatted: string; attribute: Attr } | null {
  const own = element.getAttributeNode('src');
  if (own) {
    const resolved = resolveSafeUrl(own.value, options.baseHref, options.allowedHosts, 'audio');
    return { resolved, formatted: formatResolvedUrl(resolved, options.portable), attribute: own };
  }
  const source = element.querySelector('source[src]');
  const sourceAttr = source?.getAttributeNode('src') ?? null;
  if (!sourceAttr) return null;
  const resolved = resolveSafeUrl(sourceAttr.value, options.baseHref, options.allowedHosts, 'audio');
  return { resolved, formatted: formatResolvedUrl(resolved, options.portable), attribute: sourceAttr };
}

function postProcess(
  fragment: DocumentFragment,
  options: SanitizeOptions,
): {
  attachments: ResolvedAttachment[];
  linkTexts: string[];
  attachmentNames: string[];
  voices: string[];
  inlineStructureCount: number;
  voiceMarkerCount: number;
  caption: string;
} {
  const attachments: ResolvedAttachment[] = [];
  const linkTexts: string[] = [];
  const attachmentNames: string[] = [];
  let attachmentSequence = 0;
  const usedAttachmentIds = new Set<string>();
  const attachmentElements = new Set<Element>();

  for (const element of [...fragment.querySelectorAll('*')]) {
    const tag = element.localName.toLowerCase();
    if (tag === 'a') {
      const href = getAttributeByEitherName(element, 'href');
      if (!href) continue;
      const raw = href.value.trim();
      const target = attachmentTargetForAnchor(element, options);
      const isAttachment = looksLikeAttachment(element, target?.resolved ?? null);

      if (raw.startsWith('#')) {
        const mapped = raw.slice(1);
        href.value = `#${mapped}`;
        element.removeAttribute('target');
        element.removeAttribute('download');
        element.removeAttribute('data-attachment-candidate');
        const label = textOf(element);
        if (label) linkTexts.push(label);
        continue;
      }

      if (!target) continue;
      if (isAttachment) {
        if (isPageLikeTarget(target.resolved)) {
          throw new FragmentPolicyError('outside-navigation', '附件不得指向谱页本身');
        }
        let id = (element.getAttribute('data-attachment-id') ?? '').trim();
        if (!/^[A-Za-z0-9:_-]+$/.test(id) || usedAttachmentIds.has(id)) {
          do {
            attachmentSequence += 1;
            id = `${options.fragmentId.replace(/[^A-Za-z0-9_-]/g, '_')}-a${attachmentSequence}`;
          } while (usedAttachmentIds.has(id));
        }
        usedAttachmentIds.add(id);
        attachmentElements.add(element);
        if (!element.hasAttribute('download')) element.setAttribute('download', '');
        element.setAttribute('data-attachment-id', id);
        element.setAttribute('data-attachment-target', target.resolved.targetKey);
        element.setAttribute('target', '_blank');
        element.setAttribute('rel', 'noopener noreferrer nofollow');
        element.classList.add('attachment-link');
        element.removeAttribute('data-attachment-candidate');
        href.value = target.formatted;
        const displayName = textOf(element) || element.getAttribute('aria-label') || element.getAttribute('download') || id;
        const attachment: ResolvedAttachment = {
          id,
          declaredTarget: target.formatted,
          targetKey: target.resolved.targetKey,
          resolvedHref: target.resolved.href,
          displayName,
          kind: 'link',
        };
        attachments.push(attachment);
        attachmentNames.push(displayName);
      } else {
        element.setAttribute('target', '_blank');
        element.setAttribute('rel', 'noopener noreferrer nofollow');
        element.removeAttribute('download');
        element.removeAttribute('data-attachment-candidate');
        href.value = target.formatted;
        const label = textOf(element);
        if (label) linkTexts.push(label);
      }
      continue;
    }

    if (tag === 'audio') {
      const target = attachmentTargetForAudio(element, options);
      if (!target) continue;
      let id = (element.getAttribute('data-attachment-id') ?? '').trim();
      if (!/^[A-Za-z0-9:_-]+$/.test(id) || usedAttachmentIds.has(id)) {
        do {
          attachmentSequence += 1;
          id = `${options.fragmentId.replace(/[^A-Za-z0-9_-]/g, '_')}-a${attachmentSequence}`;
        } while (usedAttachmentIds.has(id));
      }
      usedAttachmentIds.add(id);
      attachmentElements.add(element);
      element.setAttribute('data-attachment-id', id);
      element.setAttribute('data-attachment-target', target.resolved.targetKey);
      element.setAttribute('controls', '');
      if (!element.hasAttribute('preload')) element.setAttribute('preload', 'metadata');
      element.removeAttribute('autoplay');
      target.attribute.value = target.formatted;
      const displayName = element.getAttribute('aria-label') || textOf(element) || id;
      attachments.push({
        id,
        declaredTarget: target.formatted,
        targetKey: target.resolved.targetKey,
        resolvedHref: target.resolved.href,
        displayName,
        kind: 'audio',
      });
      attachmentNames.push(displayName);
      continue;
    }

    if (tag === 'img') {
      if (!element.hasAttribute('alt')) element.setAttribute('alt', '');
      if (!element.hasAttribute('loading')) element.setAttribute('loading', 'lazy');
      if (!element.hasAttribute('decoding')) element.setAttribute('decoding', 'async');
    }
  }

  for (const element of fragment.querySelectorAll('*')) {
    if (!attachmentElements.has(element)) {
      element.removeAttribute('data-attachment');
      element.removeAttribute('data-attachment-id');
      element.removeAttribute('data-attachment-target');
    }
    element.removeAttribute('data-attachment-candidate');
    element.removeAttribute('data-inert-anchor');
  }

  const voices = new Set<string>();
  for (const element of fragment.querySelectorAll('[data-voice]')) {
    const value = normalizeVisibleText(element.getAttribute('data-voice') ?? '');
    if (value) voices.add(value);
  }
  const voiceMarkerCount = fragment.querySelectorAll('[data-voice], .voice').length;
  const inlineStructureCount = fragment.querySelectorAll(INLINE_STRUCTURE_SELECTOR).length;

  const captions: string[] = [];
  for (const element of fragment.querySelectorAll(CAPTION_SELECTOR)) {
    const value = textOf(element);
    if (value) captions.push(value);
  }
  const caption = normalizeVisibleText(captions.join(' '));

  return {
    attachments,
    linkTexts,
    attachmentNames,
    voices: [...voices],
    inlineStructureCount,
    voiceMarkerCount,
    caption,
  };
}

export function sanitizeFragment(
  rawHtml: string,
  documentRef: Document,
  purifier: Purifier,
  options: SanitizeOptions,
): SanitizeResult {
  try {
    const preflight = documentRef.createElement('template');
    preflight.innerHTML = rawHtml;
    inspectFragment(preflight.content, options);
    stripAttributes(preflight.content);

    const cleaned = purifier.sanitize(
      preflight.innerHTML,
      {
        ALLOWED_TAGS: [...ALLOWED_TAGS],
        ALLOWED_ATTR: [
          'id',
          'class',
          'title',
          'lang',
          'dir',
          'role',
          'style',
          'href',
          'target',
          'download',
          'rel',
          'type',
          'hreflang',
          'referrerpolicy',
          'src',
          'alt',
          'width',
          'height',
          'loading',
          'decoding',
          'controls',
          'preload',
          'loop',
          'muted',
          'viewBox',
          'preserveAspectRatio',
          'xmlns',
          'focusable',
          'd',
          'fill',
          'fill-rule',
          'clip-rule',
          'fill-opacity',
          'stroke',
          'stroke-width',
          'stroke-linecap',
          'stroke-linejoin',
          'stroke-dasharray',
          'stroke-dashoffset',
          'stroke-opacity',
          'opacity',
          'transform',
          'cx',
          'cy',
          'r',
          'rx',
          'ry',
          'x',
          'y',
          'x1',
          'y1',
          'x2',
          'y2',
          'points',
          'offset',
          'stop-color',
          'stop-opacity',
          'gradientUnits',
          'gradientTransform',
          'clipPathUnits',
          'maskUnits',
          'patternUnits',
          'patternTransform',
          'font-size',
          'font-family',
          'font-weight',
          'text-anchor',
          'dominant-baseline',
          'textLength',
          'lengthAdjust',
          'dx',
          'dy',
          'clip-path',
          'mask',
          'colspan',
          'rowspan',
          'scope',
          'headers',
          'abbr',
          'start',
          'reversed',
          'value',
          'datetime',
          'summary',
          'xlink:href',
        ],
        ALLOW_DATA_ATTR: true,
        ALLOW_ARIA_ATTR: true,
        KEEP_CONTENT: true,
        RETURN_DOM_FRAGMENT: true,
        ADD_DATA_URI_TAGS: ['img', 'audio', 'source', 'a'],
        FORBID_TAGS: [...DANGEROUS_TAGS],
        SANITIZE_DOM: true,
        ALLOWED_URI_REGEXP: /^(?:(?:https?|data):|#|[^a-z]|[a-z+.-]+(?:[^a-z+.\-:]|$))/i,
      },
      { RETURN_DOM_FRAGMENT: true },
    ) as DocumentFragment;

    const output = documentRef.createElement('template');
    output.content.append(cleaned);
    normalizeUrlAttributes(output.content, options);
    const details = postProcess(output.content, options);
    const visibleText = normalizeVisibleText(output.content.textContent ?? '');
    const html = output.innerHTML;
    if (/<\s*(?:script|iframe|object|embed|style|form|meta|base)\b/i.test(html)) {
      throw new FragmentPolicyError('invalid-markup', '净化结果仍包含不允许的标签');
    }

    return {
      accepted: true,
      html,
      visibleText,
      ...details,
      remarks: [],
    };
  } catch (error) {
    if (error instanceof FragmentPolicyError) return rejection(error.code, error.message);
    return rejection('invalid-markup', error instanceof Error ? error.message : '未知净化错误');
  }
}
