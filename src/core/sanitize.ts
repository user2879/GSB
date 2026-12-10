import { coerceWhitelist, decideIconHost, isSafeLinkHref } from './host-policy.js';
import { decodeEntities, parseHtmlToTree, type DomNode } from './html-parse.js';
import type {
  IconLedgerEntry,
  RenderSignature,
  SafeTag,
  SanitizeResult,
  StructureOccurrence,
  IRNode,
} from './types.js';

/**
 * 白名单净化：解析树 -> 安全 IR。
 * 设计原则：
 * 1. 只允许有限的排版/结构标签与极少量属性；所有事件属性、style、data-* 一律不进入 IR；
 * 2. 不认识或不安全的结构“解包”而非整段删除，其文字继续保留；
 * 3. 图标按主机精确策略决定 show / placeholder，占位图标不带 src，绝不发起请求；
 * 4. 输出 IR 不包含任何脚本节点，DOM 适配层只通过 DOM API 构建。
 */

const KEEP_TAGS: ReadonlySet<string> = new Set([
  'p', 'br', 'div', 'span', 'strong', 'b', 'em', 'i', 'ul', 'ol', 'li', 'a', 'img',
]);

const FORMATTING_MAP: Record<string, SafeTag> = {
  b: 'strong',
  strong: 'strong',
  i: 'em',
  em: 'em',
};

const MAX_DEPTH = 256;

function textOf(nodes: IRNode[]): string {
  let out = '';
  for (const node of nodes) {
    if (node.kind === 'text') out += node.value;
    else out += textOf(node.children);
  }
  return out;
}

interface WalkContext {
  whitelist: ReadonlySet<string>;
  icons: IconLedgerEntry[];
  depth: number;
}

function convertNode(node: DomNode, ctx: WalkContext): IRNode[] {
  if (node.nodeType === 'text') {
    return [{ kind: 'text', value: decodeEntities(node.value) }];
  }
  if (ctx.depth > MAX_DEPTH) {
    // 超深输入：退化为纯文本，保证文字不丢、不爆栈。
    return node.children.flatMap((child) => convertNode(child, { ...ctx, depth: ctx.depth + 1 }));
  }
  const tag = node.tag.toLowerCase();

  if (tag === 'img') {
    return [convertImage(node, ctx)];
  }

  if (tag === 'a') {
    const hrefAttr = node.attrs.find((attr) => attr.name === 'href');
    const href = hrefAttr?.value ?? '';
    const children = node.children.flatMap((child) =>
      convertNode(child, { ...ctx, depth: ctx.depth + 1 }),
    );
    if (isSafeLinkHref(href)) {
      return [{ kind: 'element', tag: 'a', attrs: { href }, children }];
    }
    // 不安全链接（javascript:/data:/vbscript: 等）：保留文字，去掉链接外壳。
    return children;
  }

  if (KEEP_TAGS.has(tag)) {
    const safeTag: SafeTag = FORMATTING_MAP[tag] ?? (tag as SafeTag);
    if (safeTag === 'br') {
      return [{ kind: 'element', tag: 'br', attrs: {}, children: [] }];
    }
    const children = node.children.flatMap((child) =>
      convertNode(child, { ...ctx, depth: ctx.depth + 1 }),
    );
    return [{ kind: 'element', tag: safeTag, attrs: {}, children }];
  }

  // 任何其他标签（script/style/svg/iframe/未知变形标签等）：解包保留全部文字。
  return node.children.flatMap((child) => convertNode(child, { ...ctx, depth: ctx.depth + 1 }));
}

function convertImage(
  node: Extract<DomNode, { nodeType: 'element' }>,
  ctx: WalkContext,
): IRNode {
  const srcAttr = node.attrs.find((attr) => attr.name === 'src') ??
    node.attrs.find((attr) => attr.name === 'xlink:href');
  const url = srcAttr?.value ?? '';
  const altAttr = node.attrs.find((attr) => attr.name === 'alt');
  const decision = decideIconHost(url, ctx.whitelist);
  const index = ctx.icons.length;
  const entry: IconLedgerEntry = {
    index,
    url,
    decision: decision.decision,
    host: decision.host,
    reason: decision.reason,
  };
  ctx.icons.push(entry);

  if (decision.decision === 'show') {
    const attrs: Record<string, string> = {
      src: url,
      'data-icon-status': 'show',
      'data-icon-host': decision.host ?? '',
    };
    if (altAttr?.value) attrs.alt = altAttr.value;
    return { kind: 'element', tag: 'img', attrs, children: [] };
  }

  // 占位元素：不保留 src，DOM 层不会发起任何网络请求。
  const attrs: Record<string, string> = {
    'data-icon-status': 'placeholder',
    'data-icon-url': url,
    'data-icon-reason': decision.reason,
  };
  if (altAttr?.value) attrs['data-icon-alt'] = altAttr.value;
  return { kind: 'element', tag: 'span', attrs, children: [] };
}

export function sanitizeComment(source: string, whitelist: readonly string[] | ReadonlySet<string>): SanitizeResult {
  const allowed = coerceWhitelist(whitelist);
  const tree = parseHtmlToTree(source);
  const ctx: WalkContext = { whitelist: allowed, icons: [], depth: 0 };
  const nodes = tree.flatMap((node) => convertNode(node, ctx));

  const counts = {
    strong: 0,
    em: 0,
    orderedList: 0,
    unorderedList: 0,
    listItem: 0,
    link: 0,
    iconShow: 0,
    iconPlaceholder: 0,
  };

  const walkCounts = (list: IRNode[]): void => {
    for (const node of list) {
      if (node.kind !== 'element') continue;
      switch (node.tag) {
        case 'strong': counts.strong += 1; break;
        case 'em': counts.em += 1; break;
        case 'ol': counts.orderedList += 1; break;
        case 'ul': counts.unorderedList += 1; break;
        case 'li': counts.listItem += 1; break;
        case 'a': counts.link += 1; break;
        case 'img': counts.iconShow += 1; break;
        case 'span':
          if (node.attrs['data-icon-status'] === 'placeholder') counts.iconPlaceholder += 1;
          break;
        default: break;
      }
      walkCounts(node.children);
    }
  };
  walkCounts(nodes);

  return { nodes, text: textOf(nodes), icons: ctx.icons, counts };
}

function directChildren(node: IRNode, tag: SafeTag): Array<Extract<IRNode, { kind: 'element' }>> {
  if (node.kind !== 'element') return [];
  return node.children.filter((child): child is Extract<IRNode, { kind: 'element' }> =>
    child.kind === 'element' && child.tag === tag);
}

function listItemTexts(list: IRNode): string[] {
  return directChildren(list, 'li').map((item) => textOf(item.children));
}

/** 从 IR 产出与浏览器 DOM 同构的结构签名，供保留率/稳定性核对。 */
export function signatureFromSanitize(result: SanitizeResult): RenderSignature {
  const structures: StructureOccurrence[] = [];
  const walk = (list: IRNode[]): void => {
    for (const node of list) {
      if (node.kind !== 'element') continue;
      if (node.tag === 'strong') {
        structures.push({ kind: 'bold', text: textOf(node.children) });
      } else if (node.tag === 'ol') {
        structures.push({ kind: 'ordered-list', items: listItemTexts(node), text: textOf(node.children) });
      } else if (node.tag === 'ul') {
        structures.push({ kind: 'unordered-list', items: listItemTexts(node), text: textOf(node.children) });
      } else if (node.tag === 'a') {
        structures.push({ kind: 'link', href: node.attrs.href, text: textOf(node.children) });
      } else if (node.tag === 'img') {
        structures.push({
          kind: 'icon',
          url: node.attrs.src,
          decision: node.attrs['data-icon-status'] === 'show' ? 'show' : 'placeholder',
        });
      } else if (node.tag === 'span' && node.attrs['data-icon-status'] === 'placeholder') {
        structures.push({
          kind: 'icon',
          url: node.attrs['data-icon-url'],
          decision: 'placeholder',
        });
      }
      walk(node.children);
    }
  };
  walk(result.nodes);
  return { text: result.text, structures, icons: result.icons, counts: result.counts };
}
