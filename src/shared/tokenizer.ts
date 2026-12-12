export type Token =
  | { type: 'text'; value: string }
  | { type: 'open'; raw: string }
  | { type: 'close'; raw: string }
  | { type: 'comment'; value: string };

const VOID_TAGS = new Set([
  'area', 'base', 'br', 'col', 'embed', 'hr', 'img', 'input',
  'link', 'meta', 'param', 'source', 'track', 'wbr',
]);

export function isVoidTag(name: string): boolean {
  return VOID_TAGS.has(name.toLowerCase());
}

export function tokenize(input: string): Token[] {
  const tokens: Token[] = [];
  let i = 0;
  const n = input.length;
  let textStart = 0;

  const pushText = (end: number) => {
    if (end > textStart) {
      tokens.push({ type: 'text', value: input.slice(textStart, end) });
    }
  };

  while (i < n) {
    if (input[i] !== '<') {
      i += 1;
      continue;
    }
    if (input.startsWith('<!--', i)) {
      const end = input.indexOf('-->', i + 4);
      pushText(i);
      if (end === -1) {
        tokens.push({ type: 'comment', value: input.slice(i + 4) });
        i = n;
        textStart = n;
        break;
      }
      tokens.push({ type: 'comment', value: input.slice(i + 4, end) });
      i = end + 3;
      textStart = i;
      continue;
    }
    if (input[i + 1] === '?') {
      const end = input.indexOf('?>', i + 2);
      pushText(i);
      i = end === -1 ? n : end + 2;
      textStart = i;
      continue;
    }
    if (input[i + 1] === '!') {
      const end = input.indexOf('>', i + 2);
      pushText(i);
      i = end === -1 ? n : end + 1;
      textStart = i;
      continue;
    }
    const next = input[i + 1];
    if (!/[a-zA-Z/]/.test(next ?? '')) {
      i += 1;
      continue;
    }
    const end = findTagEnd(input, i + 1);
    if (end === -1) {
      i += 1;
      continue;
    }
    pushText(i);
    const raw = input.slice(i + 1, end);
    if (raw.startsWith('/')) {
      tokens.push({ type: 'close', raw: raw.slice(1).trim() });
    } else {
      tokens.push({ type: 'open', raw });
    }
    i = end + 1;
    textStart = i;
  }
  pushText(n);
  return tokens;
}

function findTagEnd(input: string, start: number): number {
  let i = start;
  const n = input.length;
  let quote: string | null = null;
  while (i < n) {
    const ch = input[i];
    if (quote) {
      if (ch === quote) quote = null;
      i += 1;
      continue;
    }
    if (ch === '"' || ch === "'") {
      quote = ch;
      i += 1;
      continue;
    }
    if (ch === '>') return i;
    if (ch === '<') return -1;
    i += 1;
  }
  return -1;
}
