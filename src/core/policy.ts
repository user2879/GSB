import type { DeclSource } from './types';

export const SOURCE_RANK: Record<DeclSource, number> = {
  'rowcol-mark': 5,
  'span-decl': 4,
  'merge-decl': 3,
  'proof-pass': 2,
  'legacy-import': 1,
};

export const SOURCE_LABEL: Record<DeclSource, string> = {
  'rowcol-mark': '单元格行列标注',
  'span-decl': '跨行跨列声明',
  'merge-decl': '合并声明',
  'proof-pass': '校对复核声明',
  'legacy-import': '旧稿导入声明',
};

export function declarationRank(source: DeclSource): number {
  return SOURCE_RANK[source] ?? 0;
}

export function compareDeclarations(
  a: { source: DeclSource; seq: number; declId: string },
  b: { source: DeclSource; seq: number; declId: string },
): number {
  const rankDiff = declarationRank(a.source) - declarationRank(b.source);
  if (rankDiff !== 0) return rankDiff;
  if (a.seq !== b.seq) return a.seq - b.seq;
  return a.declId < b.declId ? -1 : a.declId > b.declId ? 1 : 0;
}

export function sameClaim(
  a: { unitId?: string; textId?: string; rowspan?: number; colspan?: number },
  b: { unitId?: string; textId?: string; rowspan?: number; colspan?: number },
): boolean {
  return (
    (a.unitId ?? null) === (b.unitId ?? null) &&
    (a.textId ?? null) === (b.textId ?? null) &&
    (a.rowspan ?? 1) === (b.rowspan ?? 1) &&
    (a.colspan ?? 1) === (b.colspan ?? 1)
  );
}
