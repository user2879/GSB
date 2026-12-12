export interface ParsedAttribute {
  name: string;
  value: string;
  repaired: boolean;
}

export interface ParsedTag {
  name: string;
  attrs: ParsedAttribute[];
  selfClosing: boolean;
  repaired: boolean;
}

const NAME_START = /[a-zA-Z_]/;
const NAME_CHAR = /[a-zA-Z0-9_:,.\-]/;

export function parseTag(raw: string): ParsedTag {
  let s = raw.trim();
  let selfClosing = false;
  if (s.endsWith('/')) {
    selfClosing = true;
    s = s.slice(0, -1).trimEnd();
  }
  let i = 0;
  const name = readName(s, i);
  i += name.length;
  const attrs: ParsedAttribute[] = [];
  let repaired = false;

  while (i < s.length) {
    i = skipSpace(s, i);
    if (i >= s.length) break;
    const attrName = readName(s, i);
    if (!attrName) {
      repaired = true;
      i += 1;
      continue;
    }
    i += attrName.length;
    i = skipSpace(s, i);
    let value = '';
    let hasValue = false;
    if (s[i] === '=') {
      i += 1;
      i = skipSpace(s, i);
      if (s[i] === '"' || s[i] === "'") {
        const q = s[i];
        const end = s.indexOf(q, i + 1);
        if (end === -1) {
          value = s.slice(i + 1);
          i = s.length;
          repaired = true;
        } else {
          value = s.slice(i + 1, end);
          i = end + 1;
        }
      } else {
        const start = i;
        while (i < s.length && !/\s/.test(s[i]) && s[i] !== '|' && s[i] !== '=') i += 1;
        value = s.slice(start, i);
        repaired = true;
      }
      hasValue = true;
    } else if (s[i] === '|') {
      i += 1;
      i = skipSpace(s, i);
      if (s[i] === '=') {
        i += 1;
        i = skipSpace(s, i);
      }
      if (s[i] === '"' || s[i] === "'") {
        const q = s[i];
        const end = s.indexOf(q, i + 1);
        value = end === -1 ? s.slice(i + 1) : s.slice(i + 1, end);
        i = end === -1 ? s.length : end + 1;
      } else {
        const start = i;
        while (i < s.length && !/\s/.test(s[i]) && s[i] !== '|') i += 1;
        value = s.slice(start, i);
      }
      repaired = true;
      hasValue = true;
    }
    attrs.push({ name: attrName, value: hasValue ? value : '', repaired });
  }
  return { name, attrs, selfClosing, repaired };
}

function readName(s: string, start: number): string {
  let i = start;
  if (i >= s.length || !NAME_START.test(s[i])) return '';
  i += 1;
  while (i < s.length && NAME_CHAR.test(s[i])) i += 1;
  return s.slice(start, i);
}

function skipSpace(s: string, i: number): number {
  while (i < s.length && /\s/.test(s[i])) i += 1;
  return i;
}
