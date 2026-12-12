const NAMED: Record<string, string> = {
  amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", nbsp: ' ',
  copy: '©', reg: '®', trade: '™', hellip: '…', mdash: '—', ndash: '–',
  lsquo: '‘', rsquo: '’', ldquo: '“', rdquo: '”', laquo: '«', raquo: '»',
  middot: '·', bull: '•', dagger: '†', Dagger: '‡', sect: '§', para: '¶',
  deg: '°', plusmn: '±', times: '×', divide: '÷', ne: '≠', le: '≤', ge: '≥',
  micro: 'µ', para2: '¶', sup2: '²', sup3: '³', frac12: '½', frac14: '¼',
  euro: '€', pound: '£', yen: '¥', cent: '¢', hearts: '♥', star: '★',
  check: '✓', cross: '✗', arrow: '→', larr: '←', uarr: '↑', darr: '↓',
  alpha: 'α', beta: 'β', gamma: 'γ', delta: 'δ', epsilon: 'ε', theta: 'θ',
  pi: 'π', sigma: 'σ', phi: 'φ', omega: 'ω', sum: '∑', prod: '∏', integral: '∫',
  infin: '∞', radic: '√', part: '∂', nabla: '∇', isin: '∈', ni: '∋',
};

export interface EntityRepair {
  repaired: number;
  ambiguous: number;
}

export function repairEntities(input: string, repair: EntityRepair): string {
  let out = '';
  let i = 0;
  const n = input.length;
  while (i < n) {
    const amp = input.indexOf('&', i);
    if (amp === -1) {
      out += input.slice(i);
      break;
    }
    out += input.slice(i, amp);
    const semi = input.indexOf(';', amp + 1);
    if (semi === -1 || semi - amp > 12) {
      out += '&amp;';
      repair.ambiguous += 1;
      i = amp + 1;
      continue;
    }
    const body = input.slice(amp + 1, semi);
    if (/^#\d+$/.test(body)) {
      const code = parseInt(body.slice(1), 10);
      out += codePoint(code);
      repair.repaired += 1;
      i = semi + 1;
      continue;
    }
    if (/^#[xX][0-9a-fA-F]+$/.test(body)) {
      const code = parseInt(body.slice(2), 16);
      out += codePoint(code);
      repair.repaired += 1;
      i = semi + 1;
      continue;
    }
    if (/^[a-zA-Z][a-zA-Z0-9]+$/.test(body) && NAMED[body] !== undefined) {
      out += NAMED[body];
      repair.repaired += 1;
      i = semi + 1;
      continue;
    }
    out += '&amp;' + body + ';';
    repair.ambiguous += 1;
    i = semi + 1;
  }
  return out;
}

function codePoint(code: number): string {
  if (!Number.isFinite(code) || code === 0 || code > 0x10ffff) return '�';
  try {
    return String.fromCodePoint(code);
  } catch {
    return '�';
  }
}

export function escapeText(text: string): string {
  return text
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;');
}

export function escapeAttr(value: string): string {
  return escapeText(value).replace(/"/g, '&quot;');
}
