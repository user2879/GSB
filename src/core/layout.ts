import { cellKey } from './geometry';
import { compareDeclarations, sameClaim } from './policy';
import type {
  Annotation,
  BrailleManuscript,
  CellDeclaration,
  DotBlock,
  ResolvedCell,
  ResolvedManuscript,
  ResolutionWarning,
  TextEntry,
} from './types';

interface AnchorGroup {
  key: string;
  row: number;
  col: number;
  decls: CellDeclaration[];
  winner: CellDeclaration;
}

function positiveInt(value: number | undefined, fallback: number): number {
  if (typeof value === 'number' && Number.isFinite(value) && value >= 1) {
    return Math.floor(value);
  }
  return fallback;
}

export function resolveManuscript(doc: BrailleManuscript): ResolvedManuscript {
  const warnings: ResolutionWarning[] = [];
  const dotById = new Map<string, DotBlock>();
  for (const block of doc.dotBlocks) {
    if (dotById.has(block.unitId)) {
      warnings.push({ code: 'duplicate-unit', message: `点阵单元 ${block.unitId} 在点阵块序列中重复出现` });
    }
    dotById.set(block.unitId, block);
  }
  const textById = new Map<string, TextEntry>();
  const textByUnit = new Map<string, TextEntry>();
  for (const entry of doc.textFlow) {
    textById.set(entry.textId, entry);
    if (entry.unitId) textByUnit.set(entry.unitId, entry);
  }
  const annotationById = new Map<string, Annotation>();
  for (const annotation of doc.annotations) {
    annotationById.set(annotation.annotationId, annotation);
  }

  let rows = positiveInt(doc.grid?.rows, 1);
  let cols = positiveInt(doc.grid?.cols, 1);

  const groups = new Map<string, AnchorGroup>();
  for (const decl of doc.declarations) {
    if (!Number.isFinite(decl.row) || !Number.isFinite(decl.col) || decl.row < 1 || decl.col < 1) {
      warnings.push({
        code: 'bad-decl-coordinate',
        message: `声明 ${decl.declId} 的行列标注非法：row=${String(decl.row)} col=${String(decl.col)}`,
        declId: decl.declId,
      });
      continue;
    }
    const rowSpan = positiveInt(decl.rowspan, 1);
    const colSpan = positiveInt(decl.colspan, 1);
    rows = Math.max(rows, decl.row + rowSpan - 1);
    cols = Math.max(cols, decl.col + colSpan - 1);
    const key = cellKey(decl.row, decl.col);
    const existing = groups.get(key);
    if (existing) {
      existing.decls.push(decl);
    } else {
      groups.set(key, { key, row: decl.row, col: decl.col, decls: [decl], winner: decl });
    }
  }

  for (const annotation of doc.annotations) {
    const target = annotation.target ?? {};
    if (typeof target.row === 'number' && typeof target.col === 'number') {
      rows = Math.max(rows, target.row);
      cols = Math.max(cols, target.col);
    }
    if (target.unitId) {
      const ownerDecl = doc.declarations.find((decl) => decl.unitId === target.unitId);
      if (ownerDecl) {
        rows = Math.max(rows, ownerDecl.row);
        cols = Math.max(cols, ownerDecl.col);
      }
    }
  }

  const sortedGroups = [...groups.values()].sort((a, b) =>
    a.row !== b.row ? a.row - b.row : a.col - b.col,
  );

  for (const group of sortedGroups) {
    group.decls.sort(compareDeclarations);
    group.winner = group.decls[group.decls.length - 1];
  }

  const coordinateOwner: Record<string, string> = {};
  const cells: ResolvedCell[] = [];
  const cellByKey: Record<string, ResolvedCell> = {};
  const overlapKeys = new Set<string>();

  const markCovered = (anchorKey: string, row: number, col: number, rowSpan: number, colSpan: number) => {
    const covers: string[] = [];
    for (let dr = 0; dr < rowSpan; dr += 1) {
      for (let dc = 0; dc < colSpan; dc += 1) {
        const r = row + dr;
        const c = col + dc;
        if (r > rows || c > cols) continue;
        const key = cellKey(r, c);
        covers.push(key);
        const previous = coordinateOwner[key];
        if (previous && previous !== anchorKey) {
          overlapKeys.add(key);
          warnings.push({
            code: 'merge-overlap',
            message: `合并区域在坐标 ${key} 与声明锚点 ${previous} 发生重叠`,
            cellKey: key,
          });
        } else if (!previous) {
          coordinateOwner[key] = anchorKey;
        }
      }
    }
    return covers;
  };

  for (const group of sortedGroups) {
    const winner = group.winner;
    const rowSpan = positiveInt(winner.rowspan, 1);
    const colSpan = positiveInt(winner.colspan, 1);
    const covers = markCovered(group.key, group.row, group.col, rowSpan, colSpan);
    const unit = winner.unitId ? dotById.get(winner.unitId) ?? null : null;
    if (winner.unitId && !unit) {
      warnings.push({
        code: 'missing-unit',
        message: `声明 ${winner.declId} 引用的点阵单元 ${winner.unitId} 不存在于点阵块序列`,
        declId: winner.declId,
        cellKey: group.key,
      });
    }
    const text = winner.textId
      ? textById.get(winner.textId) ?? null
      : winner.unitId
        ? textByUnit.get(winner.unitId) ?? null
        : null;
    if (winner.textId && !textById.has(winner.textId)) {
      warnings.push({
        code: 'missing-text',
        message: `声明 ${winner.declId} 绑定的盲文文字条目 ${winner.textId} 不存在`,
        declId: winner.declId,
        cellKey: group.key,
      });
    }

    const conflicts: CellDeclaration[] = [];
    const repeats: CellDeclaration[] = [];
    for (const decl of group.decls) {
      if (decl.declId === winner.declId) continue;
      if (sameClaim(decl, winner)) {
        repeats.push(decl);
      } else {
        conflicts.push(decl);
      }
    }

    const cell: ResolvedCell = {
      key: group.key,
      row: group.row,
      col: group.col,
      rowSpan,
      colSpan,
      covers,
      hasDeclaration: true,
      winner,
      groupDecls: group.decls,
      conflicts,
      repeats,
      unit,
      text,
      annotations: [],
      empty: false,
    };
    cells.push(cell);
    cellByKey[group.key] = cell;
  }

  for (let row = 1; row <= rows; row += 1) {
    for (let col = 1; col <= cols; col += 1) {
      const key = cellKey(row, col);
      if (coordinateOwner[key]) continue;
      coordinateOwner[key] = key;
      const placeholder: ResolvedCell = {
        key,
        row,
        col,
        rowSpan: 1,
        colSpan: 1,
        covers: [key],
        hasDeclaration: false,
        winner: null,
        groupDecls: [],
        conflicts: [],
        repeats: [],
        unit: null,
        text: null,
        annotations: [],
        empty: true,
      };
      cells.push(placeholder);
      cellByKey[key] = placeholder;
    }
  }

  cells.sort((a, b) => (a.row !== b.row ? a.row - b.row : a.col - b.col));

  const annotationCell: Record<string, string> = {};
  const unboundAnnotations: string[] = [];

  const bindAnnotation = (annotationId: string, anchorKey: string, reason: string) => {
    const existing = annotationCell[annotationId];
    if (existing && existing !== anchorKey) {
      warnings.push({
        code: 'annotation-target-conflict',
        message: `批注 ${annotationId} 同时指向 ${existing} 与 ${anchorKey}（${reason}），按显式目标优先`,
      });
      return;
    }
    annotationCell[annotationId] = anchorKey;
  };

  const adoptionByUnit = new Map<string, string>();
  for (const cell of cells) {
    if (cell.winner?.unitId) adoptionByUnit.set(cell.winner.unitId, cell.key);
  }

  for (const annotation of doc.annotations) {
    const target = annotation.target ?? {};
    let boundKey: string | null = null;
    if (typeof target.row === 'number' && typeof target.col === 'number') {
      const targetKey = cellKey(target.row, target.col);
      boundKey = coordinateOwner[targetKey] ?? targetKey;
    } else if (target.unitId) {
      boundKey = adoptionByUnit.get(target.unitId) ?? null;
      if (!boundKey) {
        const declWithUnit = doc.declarations.find((decl) => decl.unitId === target.unitId);
        if (declWithUnit) boundKey = cellKey(declWithUnit.row, declWithUnit.col);
      }
    } else if (target.declId) {
      const decl = doc.declarations.find((item) => item.declId === target.declId);
      if (decl) boundKey = cellKey(decl.row, decl.col);
    }
    if (boundKey && cellByKey[boundKey]) {
      bindAnnotation(annotation.annotationId, boundKey, 'annotation-target');
    } else {
      unboundAnnotations.push(annotation.annotationId);
      warnings.push({
        code: 'unbound-annotation',
        message: `批注 ${annotation.annotationId} 无法挂接到任何单元格`,
      });
    }
  }

  for (const decl of doc.declarations) {
    for (const annotationId of decl.annotationIds ?? []) {
      if (!annotationById.has(annotationId)) {
        warnings.push({
          code: 'missing-annotation',
          message: `声明 ${decl.declId} 引用的批注 ${annotationId} 不存在`,
          declId: decl.declId,
        });
        continue;
      }
      if (!annotationCell[annotationId]) {
        bindAnnotation(annotationId, cellKey(decl.row, decl.col), 'declaration-link');
      }
    }
  }

  for (const annotation of doc.annotations) {
    const key = annotationCell[annotation.annotationId];
    if (key && cellByKey[key]) {
      cellByKey[key].annotations.push(annotation);
    }
  }
  for (const cell of cells) {
    cell.annotations.sort((a, b) => a.annotationId < b.annotationId ? -1 : 1);
  }

  const assignments = cells
    .filter((cell) => cell.winner?.unitId)
    .map((cell) => ({
      unitId: cell.winner!.unitId as string,
      row: cell.row,
      col: cell.col,
      cellKey: cell.key,
      declId: cell.winner!.declId,
      source: cell.winner!.source,
    }));

  const unitAdoption: Record<string, string> = {};
  for (const assignment of assignments) unitAdoption[assignment.unitId] = assignment.cellKey;

  const conflictCellCount = cells.filter((cell) => cell.conflicts.length > 0).length;
  const orphanAnnotationCount = cells.filter(
    (cell) => cell.annotations.length > 0 && !cell.hasDeclaration && !cell.unit,
  ).length;

  return {
    docId: doc.docId,
    title: doc.title,
    rows,
    cols,
    cells,
    cellByKey,
    coordinateOwner,
    assignments,
    unitAdoption,
    annotationCell,
    unboundAnnotations,
    warnings,
    stats: {
      unitCount: doc.dotBlocks.length,
      declarationCount: doc.declarations.length,
      cellCount: cells.length,
      declaredCellCount: sortedGroups.length,
      emptyCellCount: cells.filter((cell) => cell.empty).length,
      mergedCellCount: cells.filter((cell) => cell.rowSpan > 1 || cell.colSpan > 1).length,
      conflictCellCount,
      conflictDeclarationCount: cells.reduce((sum, cell) => sum + cell.conflicts.length, 0),
      repeatDeclarationCount: cells.reduce((sum, cell) => sum + cell.repeats.length, 0),
      annotationCount: doc.annotations.length,
      orphanAnnotationCount,
    },
  };
}

export interface DocSignature {
  docId: string;
  rows: number;
  cols: number;
  cells: Array<{
    key: string;
    row: number;
    col: number;
    rowSpan: number;
    colSpan: number;
    covers: string[];
    winnerDeclId: string | null;
    winnerSource: string | null;
    unitId: string | null;
    textId: string | null;
    annotationIds: string[];
    conflictDeclIds: string[];
    repeatDeclIds: string[];
  }>;
  assignments: ResolvedManuscript['assignments'];
  annotationCell: Record<string, string>;
}

export function documentSignature(resolved: ResolvedManuscript): DocSignature {
  return {
    docId: resolved.docId,
    rows: resolved.rows,
    cols: resolved.cols,
    cells: resolved.cells.map((cell) => ({
      key: cell.key,
      row: cell.row,
      col: cell.col,
      rowSpan: cell.rowSpan,
      colSpan: cell.colSpan,
      covers: [...cell.covers],
      winnerDeclId: cell.winner?.declId ?? null,
      winnerSource: cell.winner?.source ?? null,
      unitId: cell.unit?.unitId ?? null,
      textId: cell.text?.textId ?? null,
      annotationIds: cell.annotations.map((annotation) => annotation.annotationId),
      conflictDeclIds: cell.conflicts.map((decl) => decl.declId),
      repeatDeclIds: cell.repeats.map((decl) => decl.declId),
    })),
    assignments: resolved.assignments.map((item) => ({ ...item })),
    annotationCell: { ...resolved.annotationCell },
  };
}
