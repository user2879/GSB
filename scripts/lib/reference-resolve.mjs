// 独立参考实现（纯 Node ESM）：与 src/core/layout.ts 遵循同一套裁决规格，
// 供语料生成器固化 oracle，Vitest 与浏览器 E2E 再把 TypeScript 引擎/页面输出与之逐项比对。

export const SOURCE_RANK = {
  'rowcol-mark': 5,
  'span-decl': 4,
  'merge-decl': 3,
  'proof-pass': 2,
  'legacy-import': 1,
};

export function cellKey(row, col) {
  return `${row},${col}`;
}

function positiveInt(value, fallback) {
  if (typeof value === 'number' && Number.isFinite(value) && value >= 1) return Math.floor(value);
  return fallback;
}

function compareDeclarations(a, b) {
  const rankDiff = (SOURCE_RANK[a.source] ?? 0) - (SOURCE_RANK[b.source] ?? 0);
  if (rankDiff !== 0) return rankDiff;
  if (a.seq !== b.seq) return a.seq - b.seq;
  return a.declId < b.declId ? -1 : a.declId > b.declId ? 1 : 0;
}

function sameClaim(a, b) {
  return (
    (a.unitId ?? null) === (b.unitId ?? null) &&
    (a.textId ?? null) === (b.textId ?? null) &&
    (a.rowspan ?? 1) === (b.rowspan ?? 1) &&
    (a.colspan ?? 1) === (b.colspan ?? 1)
  );
}

export function referenceSignature(doc) {
  const dotById = new Map(doc.dotBlocks.map((block) => [block.unitId, block]));
  const textById = new Map(doc.textFlow.map((entry) => [entry.textId, entry]));
  const textByUnit = new Map(
    doc.textFlow.filter((entry) => entry.unitId).map((entry) => [entry.unitId, entry]),
  );
  const annotationById = new Map(doc.annotations.map((annotation) => [annotation.annotationId, annotation]));

  let rows = positiveInt(doc.grid?.rows, 1);
  let cols = positiveInt(doc.grid?.cols, 1);

  const groups = new Map();
  for (const decl of doc.declarations) {
    if (!Number.isFinite(decl.row) || !Number.isFinite(decl.col) || decl.row < 1 || decl.col < 1) continue;
    const rowSpan = positiveInt(decl.rowspan, 1);
    const colSpan = positiveInt(decl.colspan, 1);
    rows = Math.max(rows, decl.row + rowSpan - 1);
    cols = Math.max(cols, decl.col + colSpan - 1);
    const key = cellKey(decl.row, decl.col);
    if (groups.has(key)) groups.get(key).decls.push(decl);
    else groups.set(key, { key, row: decl.row, col: decl.col, decls: [decl], winner: decl });
  }

  for (const annotation of doc.annotations) {
    const target = annotation.target ?? {};
    if (typeof target.row === 'number' && typeof target.col === 'number') {
      rows = Math.max(rows, target.row);
      cols = Math.max(cols, target.col);
    }
    if (target.unitId) {
      const owner = doc.declarations.find((decl) => decl.unitId === target.unitId);
      if (owner) {
        rows = Math.max(rows, owner.row);
        cols = Math.max(cols, owner.col);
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

  const coordinateOwner = {};
  const cells = [];
  const cellByKey = {};

  for (const group of sortedGroups) {
    const winner = group.winner;
    const rowSpan = positiveInt(winner.rowspan, 1);
    const colSpan = positiveInt(winner.colspan, 1);
    const covers = [];
    for (let dr = 0; dr < rowSpan; dr += 1) {
      for (let dc = 0; dc < colSpan; dc += 1) {
        const r = group.row + dr;
        const c = group.col + dc;
        if (r > rows || c > cols) continue;
        const key = cellKey(r, c);
        covers.push(key);
        if (!coordinateOwner[key]) coordinateOwner[key] = group.key;
      }
    }
    const unit = winner.unitId ? dotById.get(winner.unitId) ?? null : null;
    const text = winner.textId
      ? textById.get(winner.textId) ?? null
      : winner.unitId
        ? textByUnit.get(winner.unitId) ?? null
        : null;
    const conflicts = [];
    const repeats = [];
    for (const decl of group.decls) {
      if (decl.declId === winner.declId) continue;
      if (sameClaim(decl, winner)) repeats.push(decl);
      else conflicts.push(decl);
    }
    const cell = {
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
      const placeholder = {
        key, row, col, rowSpan: 1, colSpan: 1, covers: [key],
        hasDeclaration: false, winner: null, groupDecls: [], conflicts: [], repeats: [],
        unit: null, text: null, annotations: [], empty: true,
      };
      cells.push(placeholder);
      cellByKey[key] = placeholder;
    }
  }
  cells.sort((a, b) => (a.row !== b.row ? a.row - b.row : a.col - b.col));

  const annotationCell = {};
  const adoptionByUnit = new Map();
  for (const cell of cells) if (cell.winner?.unitId) adoptionByUnit.set(cell.winner.unitId, cell.key);

  const bind = (id, key) => {
    if (annotationCell[id] && annotationCell[id] !== key) return;
    annotationCell[id] = key;
  };

  for (const annotation of doc.annotations) {
    const target = annotation.target ?? {};
    let boundKey = null;
    if (typeof target.row === 'number' && typeof target.col === 'number') {
      const targetKey = cellKey(target.row, target.col);
      boundKey = coordinateOwner[targetKey] ?? targetKey;
    } else if (target.unitId) {
      boundKey = adoptionByUnit.get(target.unitId) ?? null;
      if (!boundKey) {
        const owner = doc.declarations.find((decl) => decl.unitId === target.unitId);
        if (owner) boundKey = cellKey(owner.row, owner.col);
      }
    } else if (target.declId) {
      const decl = doc.declarations.find((item) => item.declId === target.declId);
      if (decl) boundKey = cellKey(decl.row, decl.col);
    }
    if (boundKey && cellByKey[boundKey]) bind(annotation.annotationId, boundKey);
  }

  for (const decl of doc.declarations) {
    for (const annotationId of decl.annotationIds ?? []) {
      if (!annotationById.has(annotationId)) continue;
      if (!annotationCell[annotationId]) bind(annotationId, cellKey(decl.row, decl.col));
    }
  }

  for (const annotation of doc.annotations) {
    const key = annotationCell[annotation.annotationId];
    if (key && cellByKey[key]) cellByKey[key].annotations.push(annotation);
  }
  for (const cell of cells) cell.annotations.sort((a, b) => (a.annotationId < b.annotationId ? -1 : 1));

  const signatureCells = cells.map((cell) => ({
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
    annotationIds: cell.annotations.map((item) => item.annotationId),
    conflictDeclIds: cell.conflicts.map((decl) => decl.declId),
    repeatDeclIds: cell.repeats.map((decl) => decl.declId),
  }));

  const assignments = cells
    .filter((cell) => cell.winner?.unitId)
    .map((cell) => ({
      unitId: cell.winner.unitId,
      row: cell.row,
      col: cell.col,
      cellKey: cell.key,
      declId: cell.winner.declId,
      source: cell.winner.source,
    }));

  return {
    docId: doc.docId,
    rows,
    cols,
    cells: signatureCells,
    assignments,
    annotationCell: { ...annotationCell },
  };
}
