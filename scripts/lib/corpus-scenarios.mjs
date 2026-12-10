import { brailleUnicode, mulberry32 } from './dot-geometry.mjs';

export const SEED = 20261211;

const TRANSCRIPTION_POOL = [
  '盲文出版校对稿', '点阵单元复核', '印前排版表格', '合作印厂交付', '协作图书馆借阅',
  '六点阵字位', '八点阵扩充', '单元格行列标注', '合并声明区域', '跨行跨列摊布',
  '批注条目挂接', '稿号登记', '文字流逐字对应', '公开字形资源', '白名单发布路径',
  '空行保留坐标', '空列保留坐标', '重复声明裁决', '矛盾声明提示', '来源可辨别',
  '窄视口滚动', '双视口几何一致', '重新载入一致', '批次隔离预览', '印厂样章',
  '图书馆盲文书', '点位序号', '校对记号', '版面网格', '复核实测',
];

const ANNOTATION_SUMMARIES = [
  '此处点阵与校对稿行列标注一致，建议通过。',
  '合并区域锚点保持在首格，单元未漂到相邻格。',
  '该格存在互相矛盾的声明，已按来源优先级采纳一条并标出其余。',
  '整行没有单元，批注仍挂在该坐标格内可见。',
  '八点阵第七、八点位置已核对。',
  '同一格重复声明内容一致，按重复登记处理。',
  '字形取自公开白名单资源，渲染正常。',
  '盲文文字条目与本格单元一一对应。',
  '窄屏横向滚动后归属未发生变化。',
  '请印厂确认点阵间距与格线。',
  '协作图书馆反馈该页可读性良好。',
  '复核人需认得出本单元的出处声明。',
  '空单元格仍保留行列坐标，版面不空白。',
  '冲突声明的来源编号已在格内提示。',
  '重新载入后挂接关系与首次一致。',
];

const ADVERSARIAL_STRINGS = [
  '<script>window.__brailleXss=1</script>',
  '<img src=x onerror="window.__brailleXss=2">',
  '"><svg onload="window.__brailleXss=3">',
  "javascript:alert('xss')",
  '<script src="https://evil.example.net/payload.js"></script>',
  '<iframe src="https://evil.example.net/frame"></iframe>',
  '﻿<b>带 BOM 与加粗标签的批注</b>',
  '${7*7} {{7*7}} 模板探测',
  '点点点⠁⠃⠉⠙⠑ 盲文 unicode 与换行\n第二行摘要',
];

export function claimedKeysOf(doc) {
  const claimed = new Set();
  for (const decl of doc.declarations) {
    const rs = decl.rowspan && decl.rowspan >= 1 ? decl.rowspan : 1;
    const cs = decl.colspan && decl.colspan >= 1 ? decl.colspan : 1;
    for (let dr = 0; dr < rs; dr += 1) {
      for (let dc = 0; dc < cs; dc += 1) claimed.add(`${decl.row + dr},${decl.col + dc}`);
    }
  }
  return claimed;
}

export class ManuscriptBuilder {
  constructor(docId, title, tags, seed) {
    this.docId = docId;
    this.tags = tags;
    this.rng = mulberry32(seed);
    this.doc = {
      schema: 'gsb-braille-proof/v1',
      docId,
      title,
      pressNo: `GSB-BR-${docId.replace(/[^A-Z0-9]+/gi, '-').toUpperCase()}`,
      grid: { rows: 1, cols: 1 },
      dotBlocks: [],
      declarations: [],
      textFlow: [],
      annotations: [],
      notes: [],
    };
    this.unitSeq = 0;
    this.declSeq = 0;
    this.textSeq = 0;
    this.annSeq = 0;
    this.noteSeq = 0;
    this.glyphKeys = new Set();
  }

  setGrid(rows, cols) {
    this.doc.grid = { rows, cols };
    return this;
  }

  randomDots(cellType = 6) {
    const count = 1 + Math.floor(this.rng() * (cellType === 6 ? 4 : 5));
    const maxDot = cellType;
    const pool = Array.from({ length: maxDot }, (_, index) => index + 1);
    for (let i = pool.length - 1; i > 0; i -= 1) {
      const j = Math.floor(this.rng() * (i + 1));
      [pool[i], pool[j]] = [pool[j], pool[i]];
    }
    return pool.slice(0, count).sort((a, b) => a - b);
  }

  addRawUnit(dots, cellType = 6, originSuffix) {
    this.unitSeq += 1;
    const unitId = `U-${String(this.unitSeq).padStart(4, '0')}`;
    const mask = dots.reduce((m, dot) => m | (1 << (dot - 1)), 0);
    const glyphId = `g${cellType}-${mask}`;
    this.glyphKeys.add(`${cellType}:${mask}`);
    const block = {
      unitId,
      cellType,
      dots: [...dots].sort((a, b) => a - b),
      glyphId,
      glyphPath: `glyphs/${glyphId}.svg`,
      origin: `点阵块序列 #${String(this.unitSeq).padStart(4, '0')}（${cellType}点${originSuffix ? `·${originSuffix}` : ''}）`,
    };
    this.doc.dotBlocks.push(block);
    return block;
  }

  addTextForUnit(block, transcription) {
    this.textSeq += 1;
    const textId = `T-${String(this.textSeq).padStart(4, '0')}`;
    this.doc.textFlow.push({
      textId,
      braille: brailleUnicode(block.dots),
      transcription: transcription ?? TRANSCRIPTION_POOL[Math.floor(this.rng() * TRANSCRIPTION_POOL.length)],
      unitId: block.unitId,
      source: '盲文文字流',
    });
    return textId;
  }

  addDeclaration(decl) {
    this.declSeq += 1;
    const declId = decl.declId ?? `D-${String(this.declSeq).padStart(4, '0')}`;
    const record = {
      declId,
      kind: decl.kind ?? 'place',
      row: decl.row,
      col: decl.col,
      ...(decl.rowspan ? { rowspan: decl.rowspan } : {}),
      ...(decl.colspan ? { colspan: decl.colspan } : {}),
      ...(decl.unitId ? { unitId: decl.unitId } : {}),
      ...(decl.textId ? { textId: decl.textId } : {}),
      ...(decl.annotationIds?.length ? { annotationIds: decl.annotationIds } : {}),
      source: decl.source ?? 'rowcol-mark',
      seq: decl.seq ?? this.declSeq,
      ...(decl.note ? { note: decl.note } : {}),
    };
    this.doc.declarations.push(record);
    return record;
  }

  placeUnit(options) {
    const { row, col, dots, cellType = 6, source = 'rowcol-mark', transcription, kind = 'place', rowspan, colspan, seq, note } = options;
    const block = this.addRawUnit(dots ?? this.randomDots(cellType), cellType);
    const textId = this.addTextForUnit(block, transcription);
    const decl = this.addDeclaration({
      kind, row, col, rowspan, colspan, unitId: block.unitId, textId, source, seq, note,
    });
    return { block, textId, decl };
  }

  addAnnotation(options) {
    this.annSeq += 1;
    const annotationId = `A-${String(this.annSeq).padStart(4, '0')}`;
    const code = options.code ?? `批注-${String(this.annSeq).padStart(3, '0')}`;
    const annotation = {
      annotationId,
      code,
      summary: options.summary ?? ANNOTATION_SUMMARIES[Math.floor(this.rng() * ANNOTATION_SUMMARIES.length)],
      ...(options.detail ? { detail: options.detail } : {}),
      target: options.target,
      ...(options.source ? { source: options.source } : { source: '批注条目表' }),
    };
    this.doc.annotations.push(annotation);
    return annotation;
  }

  addNote(category, text) {
    this.noteSeq += 1;
    this.doc.notes.push({ noteId: `N-${String(this.noteSeq).padStart(4, '0')}`, category, text });
  }

  addPadding(targetBytes) {
    const linePool = [
      '排版组交稿说明：本稿历经行列标注、合并声明与批注三轮核对，所有坐标均以校对稿标注为准。',
      '印前复核记录：点阵单元采用六点或八点阵单元序列，点位编号遵循左上起顺时针分区约定。',
      '发布范围约定：仅公开白名单登记的点阵字形与本稿数据，内部调试映射与源目录清单不进入公开目录。',
      '协作流程备注：合作印厂与协作图书馆通过对外页面只读访问，重新载入后归属与挂接关系保持一致。',
      '质量检查条目：合并区域锚点不漂移、矛盾声明只呈现一条采纳归属并在格内提示其余来源。',
      '语料完整性说明：本文件包含单格、极不均衡表格、空行空列、重复与矛盾声明、孤立批注等形态。',
    ];
    let guard = 0;
    while (this.serializedBytes() < targetBytes && guard < 20000) {
      guard += 1;
      const index = this.noteSeq;
      const line = linePool[index % linePool.length];
      const seeded = Math.floor(this.rng() * 1e9).toString(36);
      const text = `${line} 补登条目 ${String(index).padStart(5, '0')}（校验码 ${seeded}）：复核人需逐格确认单元出处、文字条目与批注编号。`;
      this.addNote('校对补登', text);
    }
  }

  serializedBytes() {
    return Buffer.byteLength(`${JSON.stringify(this.doc, null, 2)}\n`, 'utf8');
  }

  finish(targetBytes) {
    if (targetBytes) this.addPadding(targetBytes);
    return this.doc;
  }
}

function addStandardAnnotations(builder, row, col, count, rng) {
  const ids = [];
  for (let i = 0; i < count; i += 1) {
    const annotation = builder.addAnnotation({
      target: { row, col },
      summary: ANNOTATION_SUMMARIES[Math.floor(rng() * ANNOTATION_SUMMARIES.length)],
    });
    ids.push(annotation.annotationId);
  }
  return ids;
}

function buildSingleCell(builder, rng, { conflict = false, eightDot = false, annotations = 1 } = {}) {
  builder.setGrid(1, 1);
  const cellType = eightDot ? 8 : 6;
  const primary = builder.placeUnit({ row: 1, col: 1, cellType, dots: eightDot ? [1, 2, 4, 7] : [1, 2, 4] });
  for (let i = 0; i < annotations; i += 1) {
    builder.addAnnotation({ target: { row: 1, col: 1 } });
  }
  if (conflict) {
    const oldUnit = builder.addRawUnit([2, 3, 5], 6, '旧稿');
    builder.addTextForUnit(oldUnit, '旧稿归属单元');
    const mergeUnit = builder.addRawUnit([1, 3, 6], 6, '合并声明');
    builder.addTextForUnit(mergeUnit, '合并声明候选单元');
    const proofUnit = builder.addRawUnit([1, 4, 5], 6, '复核批次');
    builder.addTextForUnit(proofUnit, '复核批次候选单元');
    builder.addDeclaration({
      row: 1, col: 1, unitId: oldUnit.unitId, source: 'legacy-import', seq: 1, note: '旧导入映射',
    });
    builder.addDeclaration({
      kind: 'merge', row: 1, col: 1, rowspan: 1, colspan: 1,
      unitId: mergeUnit.unitId, source: 'merge-decl', seq: 3, note: '合并声明把单元摊到本格',
    });
    builder.addDeclaration({
      row: 1, col: 1, unitId: proofUnit.unitId, source: 'proof-pass', seq: 6, note: '复核批次改挂',
    });
    builder.addDeclaration({
      row: 1, col: 1, unitId: primary.block.unitId, textId: primary.textId,
      source: 'rowcol-mark', seq: 9, note: '行列标注最终锚定',
    });
  }
}

function buildSkewRows(builder, rng, rows, cols, density) {
  builder.setGrid(rows, cols);
  for (let r = 1; r <= rows; r += 1) {
    for (let c = 1; c <= cols; c += 1) {
      if (rng() > density) continue;
      const eight = rng() < 0.12;
      builder.placeUnit({
        row: r, col: c, cellType: eight ? 8 : 6,
        dots: builder.randomDots(eight ? 8 : 6),
      });
    }
    if (r % 40 === 0) {
      builder.addAnnotation({ target: { row: r, col: 1 } });
    }
  }
}

function buildSkewCols(builder, rng, rows, cols) {
  builder.setGrid(rows, cols);
  for (let c = 1; c <= cols; c += 1) {
    for (let r = 1; r <= rows; r += 1) {
      if (rng() < 0.82) {
        builder.placeUnit({ row: r, col: c, cellType: rng() < 0.1 ? 8 : 6 });
      }
    }
    if (c % 60 === 0) builder.addAnnotation({ target: { row: 1, col: c } });
  }
}

function buildEmptyRowsCols(builder, rng, rows, cols, emptyRows, emptyCols, orphanCells) {
  builder.setGrid(rows, cols);
  const isEmpty = (r, c) => emptyRows.includes(r) || emptyCols.includes(c);
  for (let r = 1; r <= rows; r += 1) {
    for (let c = 1; c <= cols; c += 1) {
      if (isEmpty(r, c)) continue;
      if (rng() < 0.72) builder.placeUnit({ row: r, col: c });
    }
  }
  for (const cell of orphanCells) {
    builder.addAnnotation({
      target: { row: cell.row, col: cell.col },
      summary: cell.summary ?? '该坐标整行/整列没有单元，批注必须仍显示在本格。',
    });
    if (cell.second) builder.addAnnotation({ target: { row: cell.row, col: cell.col } });
  }
}

function buildMerges(builder, rng, rows, cols, mergeCount, complex) {
  builder.setGrid(rows, cols);
  const occupied = new Set();
  const key = (r, c) => `${r},${c}`;
  const canPlace = (r, c, rs, cs) => {
    for (let dr = 0; dr < rs; dr += 1) for (let dc = 0; dc < cs; dc += 1) {
      if (r + dr > rows || c + dc > cols || occupied.has(key(r + dr, c + dc))) return false;
    }
    return true;
  };
  const commit = (r, c, rs, cs) => {
    for (let dr = 0; dr < rs; dr += 1) for (let dc = 0; dc < cs; dc += 1) occupied.add(key(r + dr, c + dc));
  };
  let made = 0;
  let guard = 0;
  while (made < mergeCount && guard < 4000) {
    guard += 1;
    const r = 1 + Math.floor(rng() * rows);
    const c = 1 + Math.floor(rng() * cols);
    const choice = rng();
    const rs = choice < 0.4 ? 1 : choice < 0.75 ? 2 : 3;
    const cs = choice < 0.4 ? 1 : choice < 0.75 ? 2 : 3;
    if (rs === 1 && cs === 1) continue;
    if (!canPlace(r, c, rs, cs)) continue;
    commit(r, c, rs, cs);
    const eight = rng() < 0.15;
    builder.placeUnit({
      row: r, col: c, rowspan: rs, colspan: cs,
      kind: rng() < 0.5 ? 'merge' : 'span',
      source: rng() < 0.5 ? 'merge-decl' : 'span-decl',
      cellType: eight ? 8 : 6,
      dots: builder.randomDots(eight ? 8 : 6),
      note: complex ? '复杂合并区域，单元摊布到覆盖格' : '合并声明附近单元锚点不得偏移',
    });
    if (rng() < 0.6) {
      const ar = r + Math.floor(rng() * rs);
      const ac = c + Math.floor(rng() * cs);
      builder.addAnnotation({ target: { row: ar, col: ac } });
    }
    made += 1;
  }
  for (let r = 1; r <= rows; r += 1) {
    for (let c = 1; c <= cols; c += 1) {
      if (!occupied.has(key(r, c)) && rng() < 0.5) builder.placeUnit({ row: r, col: c });
    }
  }
}

function buildConflictGrid(builder, rng, rows, cols, conflictCells) {
  builder.setGrid(rows, cols);
  const conflictSet = new Set(conflictCells.map(([r, c]) => `${r},${c}`));
  const claimed = claimedKeysOf(builder.doc);
  for (let r = 1; r <= rows; r += 1) {
    for (let c = 1; c <= cols; c += 1) {
      const key = `${r},${c}`;
      if (conflictSet.has(key) || claimed.has(key)) continue;
      if (rng() < 0.6) builder.placeUnit({ row: r, col: c });
    }
  }
  for (const [r, c, depth] of conflictCells) {
    const winner = builder.placeUnit({ row: r, col: c, source: 'rowcol-mark', seq: 20 + depth });
    const candidates = [
      { source: 'legacy-import', seq: 1, dots: [2, 3, 5] },
      { source: 'merge-decl', seq: 4, dots: [1, 3, 6], span: rng() < 0.4 ? 2 : 1 },
      { source: 'proof-pass', seq: 12, dots: [1, 4, 5] },
      { source: 'span-decl', seq: 16, dots: [2, 4, 6] },
    ].slice(0, depth - 1);
    for (const candidate of candidates) {
      const block = builder.addRawUnit(candidate.dots, 6, candidate.source);
      const textId = builder.addTextForUnit(block, `矛盾候选 ${block.unitId}`);
      builder.addDeclaration({
        row: r, col: c,
        ...(candidate.span > 1 ? { kind: 'merge', rowspan: candidate.span } : { kind: 'place' }),
        unitId: block.unitId, textId, source: candidate.source, seq: candidate.seq,
        note: `与采纳归属矛盾的${candidate.source}声明`,
      });
    }
    builder.addAnnotation({ target: { row: r, col: c } });
    if (rng() < 0.5) {
      const repeatBlock = winner.block;
      builder.addDeclaration({
        row: r, col: c, unitId: repeatBlock.unitId, textId: winner.textId,
        source: 'rowcol-mark', seq: 21 + depth, note: '同一标注的重复抄录，内容一致',
      });
    }
  }
}

function buildAdversarial(builder, rng, rows, cols) {
  builder.setGrid(rows, cols);
  for (let r = 1; r <= rows; r += 1) {
    for (let c = 1; c <= cols; c += 1) {
      if (rng() < 0.8) builder.placeUnit({ row: r, col: c, cellType: rng() < 0.3 ? 8 : 6 });
    }
  }
  for (let i = 0; i < ADVERSARIAL_STRINGS.length; i += 1) {
    const target = { row: 1 + (i % rows), col: 1 + ((i * 3) % cols) };
    builder.addAnnotation({
      code: `批注-安全${String(i + 1).padStart(2, '0')}`,
      summary: ADVERSARIAL_STRINGS[i],
      detail: ADVERSARIAL_STRINGS[i],
      target,
      source: '安全对抗样本',
    });
  }
  builder.doc.textFlow.push({
    textId: 'T-ADV-01',
    braille: '⠁⠃⠉',
    transcription: ADVERSARIAL_STRINGS[0],
    unitId: builder.doc.dotBlocks[0]?.unitId,
    source: '盲文文字流',
  });
}

export const FEATURE_SCENARIOS = [
  { id: 'FEAT-SINGLE-01', title: '单格稿·六点单元与批注', tags: ['single-cell', 'six-dot', 'annotation'], targetKiB: 5, build: (b, rng) => buildSingleCell(b, rng, { annotations: 1 }) },
  { id: 'FEAT-SINGLE-02', title: '单格稿·八点阵与四方矛盾声明', tags: ['single-cell', 'eight-dot', 'conflict', 'duplicate'], targetKiB: 8, build: (b, rng) => buildSingleCell(b, rng, { conflict: true, eightDot: true, annotations: 2 }) },
  { id: 'FEAT-TINY-4K', title: '最小稿·单格四 KiB 边界', tags: ['single-cell', 'size-boundary'], targetKiB: 4.2, build: (b, rng) => buildSingleCell(b, rng, { annotations: 1 }) },
  { id: 'FEAT-SKEW-ROWS-420X2', title: '极不均衡·420 行 2 列', tags: ['skew-rows', 'ratio-gt-100', 'large'], targetKiB: 300, build: (b, rng) => buildSkewRows(b, rng, 420, 2, 0.9) },
  { id: 'FEAT-SKEW-ROWS-420X3', title: '极不均衡·420 行 3 列', tags: ['skew-rows', 'ratio-gt-100', 'large'], targetKiB: 430, build: (b, rng) => buildSkewRows(b, rng, 420, 3, 0.62) },
  { id: 'FEAT-SKEW-COLS-2X260', title: '极不均衡·2 行 260 列', tags: ['skew-cols', 'ratio-gt-100'], targetKiB: 132, build: (b, rng) => buildSkewCols(b, rng, 2, 260) },
  { id: 'FEAT-SKEW-COLS-2X320', title: '极不均衡·2 行 320 列', tags: ['skew-cols', 'ratio-gt-100', 'large'], targetKiB: 168, build: (b, rng) => buildSkewCols(b, rng, 2, 320) },
  { id: 'FEAT-EMPTY-ROW', title: '整行无单元·空行与孤立批注', tags: ['empty-row', 'orphan-annotation'], targetKiB: 22, build: (b, rng) => buildEmptyRowsCols(b, rng, 12, 6, [5], [], [{ row: 9, col: 3 }, { row: 5, col: 2, second: true }]) },
  { id: 'FEAT-EMPTY-COL', title: '整列无单元·空列与孤立批注', tags: ['empty-col', 'orphan-annotation'], targetKiB: 20, build: (b, rng) => buildEmptyRowsCols(b, rng, 10, 8, [], [4], [{ row: 3, col: 7 }, { row: 6, col: 4 }]) },
  { id: 'FEAT-ORPHAN-ROW', title: '无单元行挂多条批注', tags: ['empty-row', 'orphan-annotation', 'annotation'], targetKiB: 10, build: (b, rng) => buildEmptyRowsCols(b, rng, 4, 3, [2], [], [{ row: 2, col: 1 }, { row: 2, col: 2, second: true }, { row: 2, col: 3 }]) },
  { id: 'FEAT-MERGE-NEAR', title: '合并声明邻近格回归·锚点不漂移', tags: ['merge', 'colspan', 'rowspan', 'merge-near'], targetKiB: 26, build: (b, rng) => {
    b.setGrid(8, 8);
    b.placeUnit({ row: 3, col: 2, rowspan: 2, colspan: 2, kind: 'merge', source: 'merge-decl', dots: [1, 2, 5] });
    b.placeUnit({ row: 3, col: 4, dots: [1, 3, 6] });
    b.placeUnit({ row: 5, col: 2, dots: [2, 4] });
    b.placeUnit({ row: 1, col: 1, colspan: 3, kind: 'span', source: 'span-decl', dots: [1, 4, 5, 6] });
    b.placeUnit({ row: 7, col: 6, rowspan: 2, kind: 'merge', source: 'merge-decl', dots: [3, 5, 7] });
    const claimed = claimedKeysOf(b.doc);
    for (let r = 1; r <= 8; r += 1) for (let c = 1; c <= 8; c += 1) {
      if (!claimed.has(`${r},${c}`) && rng() < 0.45) b.placeUnit({ row: r, col: c });
    }
    b.addAnnotation({ target: { row: 4, col: 3 }, summary: '批注挂在合并覆盖坐标 (4,3)，应归入 (3,2) 合并格。' });
  } },
  { id: 'FEAT-MERGE-COMPLEX', title: '复杂合并·25 个跨行列区域', tags: ['merge', 'colspan', 'rowspan'], targetKiB: 64, build: (b, rng) => buildMerges(b, rng, 20, 10, 25, true) },
  { id: 'FEAT-CONFLICT-CORE', title: '同格四方矛盾·来源裁决与提示', tags: ['conflict', 'duplicate', 'single-cell-multi'], targetKiB: 18, build: (b, rng) => buildConflictGrid(b, rng, 6, 6, [[2, 3, 4], [4, 5, 3]]) },
  { id: 'FEAT-CONFLICT-MANY', title: '八格反复声明·矛盾矩阵', tags: ['conflict', 'duplicate'], targetKiB: 44, build: (b, rng) => buildConflictGrid(b, rng, 10, 10, [[1, 1, 4], [2, 4, 3], [3, 7, 4], [5, 2, 3], [6, 6, 4], [8, 3, 3], [9, 9, 4], [10, 5, 2]]) },
  { id: 'FEAT-DUP-REPEAT', title: '同格五次一致重复声明', tags: ['duplicate', 'consistent-repeat'], targetKiB: 12, build: (b, rng) => {
    b.setGrid(3, 3);
    const main = b.placeUnit({ row: 2, col: 2, source: 'rowcol-mark', seq: 5, dots: [1, 2, 4, 5] });
    for (const [source, seq] of [['legacy-import', 1], ['proof-pass', 2], ['merge-decl', 3], ['rowcol-mark', 4]] ) {
      b.addDeclaration({ row: 2, col: 2, unitId: main.block.unitId, textId: main.textId, source, seq, note: '同一归属的重复登记' });
    }
    b.addAnnotation({ target: { row: 2, col: 2 } });
    for (let r = 1; r <= 3; r += 1) for (let c = 1; c <= 3; c += 1) if (!(r === 2 && c === 2)) b.placeUnit({ row: r, col: c });
  } },
  { id: 'FEAT-EIGHTDOT-GRID', title: '八点阵全网格', tags: ['eight-dot'], targetKiB: 34, build: (b, rng) => {
    b.setGrid(8, 8);
    for (let r = 1; r <= 8; r += 1) for (let c = 1; c <= 8; c += 1) {
      b.placeUnit({ row: r, col: c, cellType: 8, dots: b.randomDots(8) });
      if ((r + c) % 5 === 0) b.addAnnotation({ target: { row: r, col: c } });
    }
  } },
  { id: 'FEAT-ADVERSARIAL', title: '安全对抗批注与文字流', tags: ['security-adversarial', 'annotation'], targetKiB: 14, build: (b, rng) => buildAdversarial(b, rng, 5, 5) },
  { id: 'FEAT-ANN-MANY', title: '单格六条批注与摘要', tags: ['annotation', 'single-cell'], targetKiB: 9, build: (b, rng) => {
    b.setGrid(2, 2);
    b.placeUnit({ row: 1, col: 1, dots: [1, 3, 5] });
    addStandardAnnotations(b, 1, 1, 6, rng);
    b.placeUnit({ row: 2, col: 2, dots: [2, 4, 6, 8], cellType: 8 });
  } },
  { id: 'FEAT-ROW-1X40', title: '单行四十列', tags: ['skew-cols', 'small'], targetKiB: 16, build: (b, rng) => buildSkewCols(b, rng, 1, 40) },
  { id: 'FEAT-COL-40X1', title: '四十行单列', tags: ['skew-rows', 'small'], targetKiB: 16, build: (b, rng) => buildSkewRows(b, rng, 40, 1, 0.9) },
  { id: 'FEAT-MIXED-LARGE', title: '混合形态大稿·全要素', tags: ['mixed', 'merge', 'conflict', 'empty-row', 'orphan-annotation', 'eight-dot', 'large'], targetKiB: 460, build: (b, rng) => {
    buildMerges(b, rng, 40, 8, 18, true);
    buildConflictGrid(b, rng, 40, 8, [[6, 2, 3], [18, 5, 4], [30, 1, 3]]);
    b.addAnnotation({ target: { row: 39, col: 8 }, summary: '大稿末尾孤立批注。' });
  } },
  { id: 'FEAT-RELOAD-CANARY', title: '重载一致性基准稿', tags: ['reload-canary', 'merge', 'conflict', 'orphan-annotation'], targetKiB: 20, build: (b, rng) => {
    b.setGrid(6, 6);
    b.placeUnit({ row: 1, col: 1, dots: [1, 2, 3] });
    b.placeUnit({ row: 2, col: 2, rowspan: 2, colspan: 2, kind: 'merge', source: 'merge-decl', dots: [1, 4, 5] });
    b.placeUnit({ row: 4, col: 4, source: 'rowcol-mark', dots: [2, 4, 6] });
    const rival = b.addRawUnit([1, 2, 6], 6, '矛盾');
    b.addTextForUnit(rival, '矛盾单元');
    b.addDeclaration({ row: 4, col: 4, unitId: rival.unitId, source: 'proof-pass', seq: 3 });
    b.addAnnotation({ target: { row: 5, col: 6 } });
    b.addAnnotation({ target: { row: 2, col: 3 } });
    const claimed = claimedKeysOf(b.doc);
    for (let r = 1; r <= 6; r += 1) for (let c = 1; c <= 6; c += 1) {
      if (!claimed.has(`${r},${c}`) && rng() < 0.4) b.placeUnit({ row: r, col: c });
    }
  } },
];

export function buildBatchDocument(index) {
  const id = `BATCH-${String(index + 1).padStart(3, '0')}`;
  const builder = new ManuscriptBuilder(id, `连续预览批次稿 ${String(index + 1).padStart(3, '0')}`, ['batch'], SEED + 7919 + index * 131);
  const rng = builder.rng;
  const shape = index % 10;
  switch (shape) {
    case 0:
      buildSingleCell(builder, rng, { conflict: rng() < 0.5, eightDot: rng() < 0.3, annotations: 1 + Math.floor(rng() * 3) });
      builder.tags.push('single-cell');
      break;
    case 1:
      buildSkewRows(builder, rng, 100 + Math.floor(rng() * 300), 2, 0.85 + rng() * 0.1);
      builder.tags.push('skew-rows', 'ratio-gt-100');
      break;
    case 2:
      buildSkewCols(builder, rng, 2, 120 + Math.floor(rng() * 190));
      builder.tags.push('skew-cols', 'ratio-gt-100');
      break;
    case 3:
      buildMerges(builder, rng, 12, 12, 6 + Math.floor(rng() * 8), false);
      builder.tags.push('merge');
      break;
    case 4:
      buildConflictGrid(builder, rng, 8, 8, [[2 + Math.floor(rng() * 4), 2 + Math.floor(rng() * 4), 2 + Math.floor(rng() * 3)]]);
      builder.tags.push('conflict');
      break;
    case 5:
      buildEmptyRowsCols(builder, rng, 10, 6, [3 + Math.floor(rng() * 5)], [], [{ row: 3 + Math.floor(rng() * 5), col: 1 + Math.floor(rng() * 6) }]);
      builder.tags.push('empty-row', 'orphan-annotation');
      break;
    case 6:
      buildEmptyRowsCols(builder, rng, 8, 10, [], [2 + Math.floor(rng() * 6)], [{ row: 1 + Math.floor(rng() * 8), col: 2 + Math.floor(rng() * 6) }]);
      builder.tags.push('empty-col', 'orphan-annotation');
      break;
    case 7:
      builder.setGrid(6, 6);
      for (let r = 1; r <= 6; r += 1) for (let c = 1; c <= 6; c += 1) builder.placeUnit({ row: r, col: c, cellType: 8, dots: builder.randomDots(8) });
      builder.tags.push('eight-dot');
      break;
    case 8:
      buildAdversarial(builder, rng, 4, 4);
      builder.tags.push('security-adversarial');
      break;
    default:
      builder.setGrid(8, 8);
      for (let r = 1; r <= 8; r += 1) for (let c = 1; c <= 8; c += 1) {
        if (rng() < 0.75) builder.placeUnit({ row: r, col: c, cellType: rng() < 0.2 ? 8 : 6 });
      }
      builder.addAnnotation({ target: { row: 1, col: 1 } });
      builder.addAnnotation({ target: { row: 8, col: 8 } });
      builder.tags.push('mixed');
  }
  const targetKiB = 16 + Math.floor(rng() * 112);
  const doc = builder.finish(targetKiB * 1024);
  return { doc, glyphKeys: [...builder.glyphKeys], tags: builder.tags, targetBytes: targetKiB * 1024 };
}
