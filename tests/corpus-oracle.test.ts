import { describe, expect, it } from 'vitest';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { resolveManuscript, documentSignature } from '../src/core/layout';
import type { BrailleManuscript } from '../src/core/types';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const importDir = path.join(root, 'import');
const manifest = JSON.parse(fs.readFileSync(path.join(importDir, 'manifest.json'), 'utf8')) as {
  count: number;
  docs: Array<{ docId: string; bytes: number; band: string; tags: string[]; batch: boolean }>;
  batchDocIds: string[];
  batchTotalBytes: number;
};
const oracle = JSON.parse(fs.readFileSync(path.join(importDir, 'oracle.json'), 'utf8')) as {
  docs: Record<string, ReturnType<typeof documentSignature>>;
};

function loadDoc(docId: string): BrailleManuscript {
  return JSON.parse(
    fs.readFileSync(path.join(importDir, 'manuscripts', `${docId}.json`), 'utf8'),
  ) as BrailleManuscript;
}

describe('generated corpus contract', () => {
  it('contains 122 manuscripts including exactly 100 batch docs', () => {
    expect(manifest.count).toBe(122);
    expect(manifest.batchDocIds).toHaveLength(100);
    expect(manifest.batchTotalBytes).toBeLessThanOrEqual(20 * 1024 * 1024);
  });

  it('keeps every manuscript within 4 KiB..512 KiB', () => {
    for (const doc of manifest.docs) {
      expect(doc.bytes, `${doc.docId} bytes`).toBeGreaterThanOrEqual(4096);
      expect(doc.bytes, `${doc.docId} bytes`).toBeLessThanOrEqual(512 * 1024);
      expect(['le128', '128-512']).toContain(doc.band);
    }
  });

  it('covers every required pathological shape', () => {
    const allTags = new Set(manifest.docs.flatMap((doc) => doc.tags));
    for (const required of [
      'single-cell',
      'skew-rows',
      'skew-cols',
      'ratio-gt-100',
      'empty-row',
      'empty-col',
      'merge',
      'colspan',
      'rowspan',
      'conflict',
      'duplicate',
      'orphan-annotation',
      'eight-dot',
      'security-adversarial',
    ]) {
      expect(allTags.has(required), `missing tag ${required}`).toBe(true);
    }
    const ratioDocs = manifest.docs.filter((doc) => doc.tags.includes('ratio-gt-100'));
    expect(ratioDocs.length).toBeGreaterThanOrEqual(4);
  });

  it('has a 128 KiB..512 KiB band for the large-document gates', () => {
    const large = manifest.docs.filter((doc) => doc.band === '128-512');
    expect(large.length).toBeGreaterThanOrEqual(10);
  });
});

describe.each(manifest.docs.map((doc) => doc.docId))('oracle parity %s', (docId) => {
  it('TypeScript engine matches the independent reference oracle and keeps zero lost bindings', () => {
    const doc = loadDoc(docId);
    const resolved = resolveManuscript(doc);
    const signature = documentSignature(resolved);
    expect(signature).toEqual(oracle.docs[docId]);

    expect(resolved.unboundAnnotations).toEqual([]);
    expect(resolved.warnings.filter((w) => w.code === 'missing-unit' || w.code === 'unbound-annotation')).toEqual([]);

    const adoptedUnits = new Set(resolved.assignments.map((item) => item.unitId));
    const contestedUnits = new Set<string>();
    for (const cell of resolved.cells) {
      for (const decl of [...cell.conflicts, ...cell.repeats]) {
        if (decl.unitId) contestedUnits.add(decl.unitId);
      }
    }
    for (const block of doc.dotBlocks) {
      expect(
        adoptedUnits.has(block.unitId) || contestedUnits.has(block.unitId),
        `unit ${block.unitId} in ${docId} is neither adopted nor visible as a declared contender`,
      ).toBe(true);
    }

    expect(Object.keys(resolved.annotationCell)).toHaveLength(doc.annotations.length);
    expect(resolved.cells.reduce((sum, cell) => sum + cell.annotations.length, 0)).toBe(doc.annotations.length);
    for (const annotation of doc.annotations) {
      expect(resolved.annotationCell[annotation.annotationId], `annotation ${annotation.annotationId}`).toBeTruthy();
    }

    for (const decl of doc.declarations) {
      const owner = resolved.coordinateOwner[`${decl.row},${decl.col}`];
      expect(owner, `declaration ${decl.declId} coordinate must be represented`).toBeTruthy();
    }

    for (const cell of resolved.cells) {
      for (const covered of cell.covers) {
        expect(resolved.cellByKey[covered]?.key === cell.key || resolved.coordinateOwner[covered] === cell.key).toBe(true);
      }
    }
  });
});
