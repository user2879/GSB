import { describe, expect, it } from 'vitest';
import { resolveManuscript, documentSignature } from '../src/core/layout';
import { brailleUnicode, dotMask } from '../src/core/geometry';
import type { BrailleManuscript } from '../src/core/types';

function baseDoc(overrides: Partial<BrailleManuscript> = {}): BrailleManuscript {
  return {
    schema: 'gsb-braille-proof/v1',
    docId: 'TEST',
    title: '测试稿',
    grid: { rows: 2, cols: 2 },
    dotBlocks: [
      { unitId: 'U1', cellType: 6, dots: [1, 2, 4], glyphId: 'g6-11', glyphPath: 'glyphs/g6-11.svg', origin: 'test' },
    ],
    declarations: [
      { declId: 'D1', kind: 'place', row: 1, col: 1, unitId: 'U1', textId: 'T1', source: 'rowcol-mark', seq: 1 },
    ],
    textFlow: [{ textId: 'T1', braille: '⠋', transcription: '测试', unitId: 'U1' }],
    annotations: [],
    ...overrides,
  };
}

describe('braille geometry', () => {
  it('maps dot numbers to braille unicode bitmask', () => {
    expect(dotMask([1, 2, 4])).toBe(11);
    expect(brailleUnicode([1, 2, 4])).toBe('⠋');
    expect(brailleUnicode([1, 2, 3, 4, 5, 6])).toBe('⠿');
    expect(brailleUnicode([1, 2, 3, 4, 5, 6, 7, 8])).toBe('⣿');
    expect(dotMask([7, 8])).toBe(192);
  });
});

describe('resolveManuscript placement', () => {
  it('places a single cell at its exact annotation coordinate', () => {
    const resolved = resolveManuscript(baseDoc());
    expect(resolved.cellByKey['1,1'].unit?.unitId).toBe('U1');
    expect(resolved.assignments).toEqual([
      { unitId: 'U1', row: 1, col: 1, cellKey: '1,1', declId: 'D1', source: 'rowcol-mark' },
    ]);
    expect(resolved.rows).toBe(2);
    expect(resolved.cols).toBe(2);
    expect(resolved.cellByKey['1,2'].empty).toBe(true);
  });

  it('renders a one-cell manuscript as a single visible cell without blank layout', () => {
    const doc = baseDoc({ grid: { rows: 1, cols: 1 } });
    const resolved = resolveManuscript(doc);
    expect(resolved.cells).toHaveLength(1);
    expect(resolved.cells[0].key).toBe('1,1');
    expect(resolved.cells[0].unit?.unitId).toBe('U1');
  });

  it('keeps a merge anchor at the top-left and covers spanned coordinates', () => {
    const doc = baseDoc({
      grid: { rows: 4, cols: 4 },
      dotBlocks: [
        { unitId: 'M', cellType: 6, dots: [1, 5], glyphId: 'g6-17', glyphPath: 'glyphs/g6-17.svg', origin: 'm' },
        { unitId: 'N', cellType: 6, dots: [2], glyphId: 'g6-2', glyphPath: 'glyphs/g6-2.svg', origin: 'n' },
      ],
      declarations: [
        { declId: 'MG1', kind: 'merge', row: 2, col: 2, rowspan: 2, colspan: 2, unitId: 'M', source: 'merge-decl', seq: 1 },
        { declId: 'D2', kind: 'place', row: 2, col: 4, unitId: 'N', source: 'rowcol-mark', seq: 2 },
      ],
    });
    const resolved = resolveManuscript(doc);
    const mergeCell = resolved.cellByKey['2,2'];
    expect(mergeCell.rowSpan).toBe(2);
    expect(mergeCell.colSpan).toBe(2);
    expect(mergeCell.covers.sort()).toEqual(['2,2', '2,3', '3,2', '3,3']);
    expect(resolved.coordinateOwner['3,3']).toBe('2,2');
    expect(resolved.cellByKey['2,3']).toBeUndefined();
    expect(resolved.cellByKey['2,4'].unit?.unitId).toBe('N');
    expect(resolved.coordinateOwner['2,4']).toBe('2,4');
  });

  it('does not move a unit near a merge into the adjacent cell', () => {
    const doc = baseDoc({
      grid: { rows: 3, cols: 4 },
      dotBlocks: [
        { unitId: 'MERGED', cellType: 6, dots: [1], glyphId: 'g6-1', glyphPath: 'glyphs/g6-1.svg', origin: 'm' },
        { unitId: 'NEAR', cellType: 6, dots: [4], glyphId: 'g6-8', glyphPath: 'glyphs/g6-8.svg', origin: 'n' },
      ],
      declarations: [
        { declId: 'MG', kind: 'merge', row: 1, col: 1, rowspan: 2, colspan: 2, unitId: 'MERGED', source: 'merge-decl', seq: 1 },
        { declId: 'NEAR-D', kind: 'place', row: 1, col: 3, unitId: 'NEAR', source: 'rowcol-mark', seq: 2 },
      ],
    });
    const resolved = resolveManuscript(doc);
    expect(resolved.cellByKey['1,3'].unit?.unitId).toBe('NEAR');
    expect(resolved.cellByKey['1,2']).toBeUndefined();
    expect(resolved.coordinateOwner['1,2']).toBe('1,1');
    const nearAssignment = resolved.assignments.find((item) => item.unitId === 'NEAR');
    expect(nearAssignment?.col).toBe(3);
  });

  it('resolves contradictory duplicate declarations to one source-discernible winner with visible losers', () => {
    const doc = baseDoc({
      grid: { rows: 1, cols: 1 },
      dotBlocks: [
        { unitId: 'WIN', cellType: 6, dots: [1], glyphId: 'g6-1', glyphPath: 'glyphs/g6-1.svg', origin: 'w' },
        { unitId: 'LOSE-OLD', cellType: 6, dots: [2], glyphId: 'g6-2', glyphPath: 'glyphs/g6-2.svg', origin: 'l' },
        { unitId: 'LOSE-MERGE', cellType: 6, dots: [3], glyphId: 'g6-4', glyphPath: 'glyphs/g6-4.svg', origin: 'l' },
      ],
      declarations: [
        { declId: 'OLD', kind: 'place', row: 1, col: 1, unitId: 'LOSE-OLD', source: 'legacy-import', seq: 1 },
        { declId: 'MG', kind: 'merge', row: 1, col: 1, unitId: 'LOSE-MERGE', source: 'merge-decl', seq: 3 },
        { declId: 'RC', kind: 'place', row: 1, col: 1, unitId: 'WIN', source: 'rowcol-mark', seq: 9 },
      ],
    });
    const resolved = resolveManuscript(doc);
    const cell = resolved.cellByKey['1,1'];
    expect(cell.winner?.declId).toBe('RC');
    expect(cell.unit?.unitId).toBe('WIN');
    expect(cell.conflicts.map((decl) => decl.declId).sort()).toEqual(['MG', 'OLD']);
    expect(resolved.assignments).toHaveLength(1);
    expect(resolved.assignments[0].unitId).toBe('WIN');
  });

  it('treats identical repeated declarations as repeats without changing attribution', () => {
    const doc = baseDoc({
      grid: { rows: 1, cols: 1 },
      declarations: [
        { declId: 'D1', kind: 'place', row: 1, col: 1, unitId: 'U1', textId: 'T1', source: 'rowcol-mark', seq: 1 },
        { declId: 'D2', kind: 'place', row: 1, col: 1, unitId: 'U1', textId: 'T1', source: 'rowcol-mark', seq: 2 },
      ],
    });
    const resolved = resolveManuscript(doc);
    const cell = resolved.cellByKey['1,1'];
    expect(cell.winner?.declId).toBe('D2');
    expect(cell.repeats.map((decl) => decl.declId)).toEqual(['D1']);
    expect(cell.conflicts).toHaveLength(0);
    expect(cell.unit?.unitId).toBe('U1');
  });

  it('binds orphan annotations on unit-less rows to the coordinate cell', () => {
    const doc = baseDoc({
      grid: { rows: 3, cols: 3 },
      declarations: [
        { declId: 'D1', kind: 'place', row: 1, col: 1, unitId: 'U1', textId: 'T1', source: 'rowcol-mark', seq: 1 },
      ],
      annotations: [
        { annotationId: 'A1', code: '批注-001', summary: '整行无单元但必须显示', target: { row: 2, col: 2 } },
      ],
    });
    const resolved = resolveManuscript(doc);
    expect(resolved.annotationCell.A1).toBe('2,2');
    const orphanCell = resolved.cellByKey['2,2'];
    expect(orphanCell.empty).toBe(true);
    expect(orphanCell.annotations.map((a) => a.annotationId)).toEqual(['A1']);
    expect(resolved.stats.orphanAnnotationCount).toBe(1);
    expect(resolved.unboundAnnotations).toEqual([]);
  });

  it('binds annotations targeting a covered coordinate to the merge anchor', () => {
    const doc = baseDoc({
      grid: { rows: 3, cols: 3 },
      dotBlocks: [
        { unitId: 'M', cellType: 6, dots: [1], glyphId: 'g6-1', glyphPath: 'glyphs/g6-1.svg', origin: 'm' },
      ],
      declarations: [
        { declId: 'MG', kind: 'merge', row: 1, col: 1, rowspan: 2, colspan: 2, unitId: 'M', source: 'merge-decl', seq: 1 },
      ],
      annotations: [
        { annotationId: 'A9', code: '批注-009', summary: '覆盖坐标批注', target: { row: 2, col: 2 } },
      ],
    });
    const resolved = resolveManuscript(doc);
    expect(resolved.annotationCell.A9).toBe('1,1');
    expect(resolved.cellByKey['1,1'].annotations[0].annotationId).toBe('A9');
  });

  it('produces a stable signature for reload comparison', () => {
    const doc = baseDoc();
    const first = documentSignature(resolveManuscript(doc));
    const second = documentSignature(resolveManuscript(JSON.parse(JSON.stringify(doc))));
    expect(second).toEqual(first);
  });
});
