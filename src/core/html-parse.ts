/**
 * 面向批注语料的容错 HTML 分词与树构建器。
 * 不使用正则“删标签”，而是做一次完整扫描：注释/doctype/处理指令被丢弃，
 * script/style 等原始文本元素的内容按纯文本保留，畸形标签尽量恢复为树节点。
 * 解析结果只作为后续白名单转换的输入；本模块不执行任何脚本。
 */

export interface DomText {
  nodeType: 'text';
  value: string;
}

export interface DomElement {
  nodeType: 'element';
  tag: string;
  attrs: Array<{ name: string; value: string }>;
  children: DomNode[];
}

export type DomNode = DomText | DomElement;

const VOID_TAGS = new Set([
  'img', 'br', 'hr', 'input', 'meta', 'link', 'source', 'area', 'base',
  'col', 'embed', 'param', 'track', 'wbr',
]);

const RAWTEXT_TAGS = new Set(['script', 'style']);

const NAMED_ENTITIES: Record<string, number> = {
  amp: 0x26, lt: 0x3c, gt: 0x3e, quot: 0x22, apos: 0x27, nbsp: 0xa0,
  copy: 0xa9, reg: 0xae, trade: 0x2122, hellip: 0x2026, mdash: 0x2014,
  ndash: 0x2013, lsquo: 0x2018, rsquo: 0x2019, ldquo: 0x201c, rdquo: 0x201d,
  times: 0xd7, divide: 0xf7, deg: 0xb0, plusmn: 0xb1, cent: 0xa2,
  pound: 0xa3, yen: 0xa5, euro: 0x20ac, sect: 0xa7, para: 0xb6,
  middot: 0xb7, bull: 0x2022, laquo: 0xab, raquo: 0xbb, nbsp2: 0xa0,
};

export function decodeEntities(input: string): string {
  return input.replace(/&(#x[0-9a-fA-F]+|#\d+|[a-zA-Z][a-zA-Z0-9]{1,15});?/g, (match, body: string) => {
    if (body[0] === '#') {
      const code = body[1] === 'x' || body[1] === 'X'
        ? parseInt(body.slice(2), 16)
        : parseInt(body.slice(1), 10);
      if (Number.isFinite(code) && code >= 0 && code <= 0x10ffff) {
        try {
          return String.fromCodePoint(code);
        } catch {
          return match;
        }
      }
      return match;
    }
    const code = NAMED_ENTITIES[body.toLowerCase()];
    return code === undefined ? match : String.fromCodePoint(code);
  });
}

interface AttrToken {
  name: string;
  value: string;
}

function isWhitespace(ch: string | undefined): boolean {
  return ch === ' ' || ch === '\t' || ch === '\n' || ch === '\r' || ch === '\f';
}

/** 解析一个开/闭标签内部（从标签名首字符之后开始，i 指向标签名）。返回标签信息与新索引（指向 '>' 之后）。 */
function scanTag(source: string, start: number): {
  tagName: string;
  isClose: boolean;
  selfClosing: boolean;
  attrs: AttrToken[];
  end: number;
} | null {
  let i = start;
  const isClose = source[i] === '/';
  if (isClose) i += 1;
  let name = '';
  while (i < source.length) {
    const ch = source[i];
    if (isWhitespace(ch) || ch === '>' || ch === '/') break;
    name += ch;
    i += 1;
  }
  name = name.toLowerCase();
  const attrs: AttrToken[] = [];
  let selfClosing = false;

  while (i < source.length) {
    const ch = source[i];
    if (isWhitespace(ch)) {
      i += 1;
      continue;
    }
    if (ch === '/') {
      selfClosing = true;
      i += 1;
      continue;
    }
    if (ch === '>') {
      i += 1;
      break;
    }
    // 属性名
    let attrName = '';
    while (i < source.length) {
      const c = source[i];
      if (isWhitespace(c) || c === '=' || c === '>' || c === '/') break;
      attrName += c;
      i += 1;
    }
    attrName = attrName.toLowerCase();
    let attrValue = '';
    while (i < source.length && isWhitespace(source[i])) i += 1;
    if (source[i] === '=') {
      i += 1;
      while (i < source.length && isWhitespace(source[i])) i += 1;
      if (source[i] === '"' || source[i] === "'") {
        const quote = source[i];
        i += 1;
        const valueStart = i;
        while (i < source.length && source[i] !== quote) i += 1;
        attrValue = source.slice(valueStart, i);
        if (source[i] === quote) i += 1;
      } else {
        const valueStart = i;
        while (i < source.length && !isWhitespace(source[i]) && source[i] !== '>') i += 1;
        attrValue = source.slice(valueStart, i);
      }
    }
    if (attrName) attrs.push({ name: attrName, value: attrValue });
  }
  return { tagName: name, isClose, selfClosing, attrs, end: i };
}

/** 找到 rawtext 元素的闭合标签位置；返回闭合标签结束后的索引。 */
function scanRawText(source: string, tagName: string, from: number): { text: string; end: number } {
  const closer = new RegExp(`</${tagName}(?=[\\s/>])`, 'gi');
  closer.lastIndex = from;
  const match = closer.exec(source);
  if (!match) {
    return { text: source.slice(from), end: source.length };
  }
  const text = source.slice(from, match.index);
  let end = match.index + match[0].length;
  while (end < source.length && source[end] !== '>') end += 1;
  if (source[end] === '>') end += 1;
  return { text, end };
}

export function parseHtmlToTree(source: string): DomNode[] {
  const root: DomElement = { nodeType: 'element', tag: '#root', attrs: [], children: [] };
  const stack: DomElement[] = [root];
  let i = 0;

  const current = (): DomElement => stack[stack.length - 1] ?? root;

  const append = (node: DomNode): void => {
    current().children.push(node);
  };

  const popTo = (tag: string): void => {
    for (let depth = stack.length - 1; depth >= 1; depth -= 1) {
      if (stack[depth].tag === tag) {
        stack.length = depth;
        return;
      }
    }
  };

  while (i < source.length) {
    if (source[i] !== '<') {
      const next = source.indexOf('<', i);
      const end = next === -1 ? source.length : next;
      append({ nodeType: 'text', value: source.slice(i, end) });
      i = end;
      continue;
    }

    // 注释
    if (source.startsWith('<!--', i)) {
      const close = source.indexOf('-->', i + 4);
      i = close === -1 ? source.length : close + 3;
      continue;
    }
    // CDATA
    if (source.startsWith('<![CDATA[', i)) {
      const close = source.indexOf(']]>', i + 9);
      const end = close === -1 ? source.length : close;
      append({ nodeType: 'text', value: source.slice(i + 9, end) });
      i = close === -1 ? source.length : close + 3;
      continue;
    }
    // doctype / 其他声明 <!...>
    if (source[i + 1] === '!') {
      const close = source.indexOf('>', i);
      i = close === -1 ? source.length : close + 1;
      continue;
    }
    // 处理指令 <?...?>
    if (source[i + 1] === '?') {
      const close = source.indexOf('>', i);
      i = close === -1 ? source.length : close + 1;
      continue;
    }

    const tag = scanTag(source, i + 1);
    if (!tag || !tag.tagName) {
      append({ nodeType: 'text', value: '<' });
      i += 1;
      continue;
    }
    i = tag.end;

    if (tag.isClose) {
      if (tag.tagName === 'li' && current().tag === 'li') {
        stack.pop();
      }
      popTo(tag.tagName);
      continue;
    }

    // RAWTEXT：script/style 内容整体作为文本子节点保留（安全转换时不会成为可执行元素）。
    if (RAWTEXT_TAGS.has(tag.tagName) && !tag.selfClosing) {
      const raw = scanRawText(source, tag.tagName, i);
      const element: DomElement = { nodeType: 'element', tag: tag.tagName, attrs: tag.attrs, children: [] };
      append(element);
      if (raw.text) element.children.push({ nodeType: 'text', value: raw.text });
      i = raw.end;
      continue;
    }

    const element: DomElement = { nodeType: 'element', tag: tag.tagName, attrs: tag.attrs, children: [] };
    append(element);

    if (VOID_TAGS.has(tag.tagName) || tag.selfClosing) {
      // 空元素不入栈，避免吞掉后续兄弟文本。
      continue;
    }

    // 容错：<li> 新开时隐式关闭同层未闭合的 li。
    if (tag.tagName === 'li' && current().tag === 'li') {
      stack.pop();
      current().children.push(element);
      stack.push(element);
      continue;
    }
    stack.push(element);
  }

  return root.children;
}
