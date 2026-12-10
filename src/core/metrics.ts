import type {
  AnnotationComment,
  LegalStructureLabel,
  RenderSignature,
  StructureOccurrence,
} from './types.js';

/**
 * 指标口径：
 * - 保留率分母 = 语料中 legalStructures 标注的合法结构总数；
 *   分子 = 渲染签名中能与标注逐一匹配（类别 + 关键文字/href/url/条目）的结构数。
 * - 字面一致率 = 所有批注 expectedVisibleText 与渲染 text 的 LCS 字符匹配占比，
 *   同时统计逐条完全一致比例。
 */

export function lcsLength(a: string, b: string): number {
  if (a.length === 0 || b.length === 0) return 0;
  // 语料单条很短；用滚动数组即可。
  let previous = new Array<number>(b.length + 1).fill(0);
  let current = new Array<number>(b.length + 1).fill(0);
  for (let i = 1; i <= a.length; i += 1) {
    current[0] = 0;
    const ai = a.charCodeAt(i - 1);
    for (let j = 1; j <= b.length; j += 1) {
      if (ai === b.charCodeAt(j - 1)) {
        current[j] = previous[j - 1] + 1;
      } else {
        current[j] = Math.max(previous[j], current[j - 1]);
      }
    }
    [previous, current] = [current, previous];
  }
  return previous[b.length];
}

export interface TextFidelityReport {
  totalExpectedChars: number;
  matchedChars: number;
  charAccuracy: number;
  exactItems: number;
  totalItems: number;
  exactItemRate: number;
  mismatches: Array<{ id: string; expected: string; actual: string }>;
}

export function evaluateTextFidelity(comments: AnnotationComment[], signatures: Map<string, RenderSignature>): TextFidelityReport {
  let totalExpectedChars = 0;
  let matchedChars = 0;
  let exactItems = 0;
  const mismatches: TextFidelityReport['mismatches'] = [];
  for (const comment of comments) {
    const actual = signatures.get(comment.id)?.text ?? '';
    const expected = comment.expectedVisibleText;
    totalExpectedChars += expected.length;
    matchedChars += lcsLength(expected, actual);
    if (expected === actual) {
      exactItems += 1;
    } else {
      mismatches.push({ id: comment.id, expected, actual });
    }
  }
  return {
    totalExpectedChars,
    matchedChars,
    charAccuracy: totalExpectedChars === 0 ? 1 : matchedChars / totalExpectedChars,
    exactItems,
    totalItems: comments.length,
    exactItemRate: comments.length === 0 ? 0 : exactItems / comments.length,
    mismatches: mismatches.slice(0, 50),
  };
}

function occurrenceMatchesLabel(occurrence: StructureOccurrence, label: LegalStructureLabel): boolean {
  if (occurrence.kind !== label.kind) return false;
  switch (label.kind) {
    case 'bold':
      return occurrence.text === label.text;
    case 'link':
      return occurrence.href === label.href && occurrence.text === label.text;
    case 'icon':
      return occurrence.url === label.url && occurrence.decision === 'show';
    case 'ordered-list':
    case 'unordered-list':
      return Array.isArray(occurrence.items) &&
        Array.isArray(label.items) &&
        occurrence.items.length === label.items.length &&
        occurrence.items.every((item, index) => item === label.items![index]);
    default:
      return false;
  }
}

export interface RetentionReport {
  denominator: number;
  numerator: number;
  rate: number;
  byKind: Record<string, { labeled: number; retained: number }>;
  unmatched: Array<{ commentId: string; labelId: string; kind: string; detail?: string }>;
}

/** 贪心匹配标注结构与渲染结构（按类别分组后顺序匹配，兼容重复结构）。 */
export function evaluateRetention(
  comments: AnnotationComment[],
  signatures: Map<string, RenderSignature>,
): RetentionReport {
  const byKind: RetentionReport['byKind'] = {};
  let denominator = 0;
  let numerator = 0;
  const unmatched: RetentionReport['unmatched'] = [];

  for (const comment of comments) {
    const signature = signatures.get(comment.id);
    const occurrences = signature ? [...signature.structures] : [];
    for (const label of comment.legalStructures) {
      denominator += 1;
      const bucket = byKind[label.kind] ??= { labeled: 0, retained: 0 };
      bucket.labeled += 1;
      const index = occurrences.findIndex((occ) => occurrenceMatchesLabel(occ, label));
      if (index >= 0) {
        occurrences.splice(index, 1);
        numerator += 1;
        bucket.retained += 1;
      } else {
        unmatched.push({
          commentId: comment.id,
          labelId: label.id,
          kind: label.kind,
          detail: label.text ?? label.href ?? label.url ?? label.items?.join(' / '),
        });
      }
    }
  }
  return {
    denominator,
    numerator,
    rate: denominator === 0 ? 0 : numerator / denominator,
    byKind,
    unmatched: unmatched.slice(0, 100),
  };
}

export interface IconDecisionReport {
  total: number;
  show: number;
  placeholder: number;
  mismatches: Array<{ commentId: string; iconId: string; url: string; expected: string; actual: string; reason: string }>;
}

export function evaluateIconDecisions(
  comments: AnnotationComment[],
  signatures: Map<string, RenderSignature>,
): IconDecisionReport {
  let show = 0;
  let placeholder = 0;
  const mismatches: IconDecisionReport['mismatches'] = [];
  for (const comment of comments) {
    const ledger = signatures.get(comment.id)?.icons ?? [];
    comment.icons.forEach((label, index) => {
      const actual = ledger[index]?.decision;
      if (label.expected === 'show') show += 1;
      else placeholder += 1;
      if (actual !== label.expected) {
        mismatches.push({
          commentId: comment.id,
          iconId: label.id,
          url: label.url,
          expected: label.expected,
          actual: actual ?? 'missing',
          reason: ledger[index]?.reason ?? '渲染签名缺少该图标条目',
        });
      }
    });
  }
  return { total: show + placeholder, show, placeholder, mismatches };
}

/** 从真实 DOM 内容根提取与 signatureFromSanitize 同构的签名。 */
export function signatureFromDom(root: HTMLElement): RenderSignature {
  const structures: StructureOccurrence[] = [];
  const icons: RenderSignature['icons'] = [];
  const counts: RenderSignature['counts'] = {
    strong: 0, em: 0, orderedList: 0, unorderedList: 0, listItem: 0,
    link: 0, iconShow: 0, iconPlaceholder: 0,
  };
  const text = root.textContent ?? '';

  root.querySelectorAll('strong,b').forEach((el) => {
    counts.strong += 1;
    structures.push({ kind: 'bold', text: el.textContent ?? '' });
  });
  root.querySelectorAll('em,i').forEach(() => { counts.em += 1; });
  root.querySelectorAll('ol').forEach((el) => {
    counts.orderedList += 1;
    const items = Array.from(el.children).filter((li) => li.tagName === 'LI').map((li) => li.textContent ?? '');
    counts.listItem += items.length;
    structures.push({ kind: 'ordered-list', items, text: el.textContent ?? '' });
  });
  root.querySelectorAll('ul').forEach((el) => {
    counts.unorderedList += 1;
    const items = Array.from(el.children).filter((li) => li.tagName === 'LI').map((li) => li.textContent ?? '');
    counts.listItem += items.length;
    structures.push({ kind: 'unordered-list', items, text: el.textContent ?? '' });
  });
  root.querySelectorAll('a[href]').forEach((el) => {
    counts.link += 1;
    structures.push({ kind: 'link', href: el.getAttribute('href') ?? '', text: el.textContent ?? '' });
  });
  root.querySelectorAll('img[data-icon-status="show"]').forEach((el, index) => {
    counts.iconShow += 1;
    const url = el.getAttribute('src') ?? '';
    structures.push({ kind: 'icon', url, decision: 'show' });
    icons.push({ index, url, decision: 'show', host: el.getAttribute('data-icon-host'), reason: 'dom-show' });
  });
  root.querySelectorAll('span[data-icon-status="placeholder"]').forEach((el, index) => {
    counts.iconPlaceholder += 1;
    const url = el.getAttribute('data-icon-url') ?? '';
    structures.push({ kind: 'icon', url, decision: 'placeholder' });
    icons.push({ index, url, decision: 'placeholder', host: null, reason: el.getAttribute('data-icon-reason') ?? '' });
  });
  return { text, structures, icons, counts };
}

export function percentile(values: number[], p: number): number {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  const position = (sorted.length - 1) * p;
  const lower = Math.floor(position);
  const upper = Math.ceil(position);
  if (lower === upper) return sorted[lower];
  const fraction = position - lower;
  return sorted[lower] * (1 - fraction) + sorted[upper] * fraction;
}
