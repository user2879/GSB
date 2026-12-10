import { describe, expect, it } from 'vitest';
import { adjacentExistingPage, applyDelta, cloneSnapshot } from '../../src/core/snapshot';
import type { VolumeDelta, VolumeSnapshot } from '../../src/core/types';

function baseSnapshot(): VolumeSnapshot {
  return {
    volumeId: 'vol-1',
    revision: 1,
    pages: [
      { pageId: 'p0001', ordinal: 1, imageId: 'i1', width: 10, height: 20, bytes: 100 },
      { pageId: 'p0002', ordinal: 2, imageId: 'i2', width: 10, height: 20, bytes: 200 },
      { pageId: 'p0003', ordinal: 3, imageId: 'i3', width: 10, height: 20, bytes: 300 },
    ],
    transcripts: [
      { entryId: 'e1', pageId: 'p0001', text: 'أ', empty: false },
      { entryId: 'e2', pageId: 'p0002', text: '', empty: true },
    ],
  };
}

describe('applyDelta', () => {
  it('应用仅改动个别转写段落的修订，并保留页码与影像清单', () => {
    const delta: VolumeDelta = {
      volumeId: 'vol-1',
      fromRevision: 1,
      toRevision: 2,
      pages: [],
      transcripts: [
        { kind: 'upsert', entry: { entryId: 'e2', pageId: 'p0002', text: 'ب', empty: false } },
      ],
    };
    const result = applyDelta(baseSnapshot(), delta);
    expect(result.snapshot.revision).toBe(2);
    expect(result.snapshot.pages).toHaveLength(3);
    expect(result.removedPageIds).toEqual([]);
    expect(result.addedPageIds).toEqual([]);
    expect(result.changedTranscriptEntryIds).toEqual(['e2']);
    const entry = result.snapshot.transcripts.find((item) => item.entryId === 'e2');
    expect(entry?.text).toBe('ب');
    expect(entry?.empty).toBe(false);
  });

  it('应用删除并新增影像页的修订，移除孤立转写并标记处置结果', () => {
    const delta: VolumeDelta = {
      volumeId: 'vol-1',
      fromRevision: 1,
      toRevision: 3,
      pages: [
        { kind: 'remove', pageId: 'p0002' },
        {
          kind: 'upsert',
          page: { pageId: 'p0004', ordinal: 4, imageId: 'i4', width: 10, height: 20, bytes: 400 },
        },
      ],
      transcripts: [
        { kind: 'remove', entryId: 'e2' },
        {
          kind: 'upsert',
          entry: { entryId: 'e4', pageId: 'p0004', text: 'ت', empty: false },
        },
      ],
    };
    const result = applyDelta(baseSnapshot(), delta);
    expect(result.removedPageIds).toEqual(['p0002']);
    expect(result.addedPageIds).toEqual(['p0004']);
    expect(result.snapshot.pages.map((page) => page.pageId)).toEqual(['p0001', 'p0003', 'pp0004'.slice(1)]);
    expect(result.snapshot.transcripts.map((entry) => entry.entryId).sort()).toEqual(['e1', 'e4']);
  });

  it('基线修订不匹配时拒绝应用，避免错配', () => {
    const delta: VolumeDelta = {
      volumeId: 'vol-1',
      fromRevision: 9,
      toRevision: 10,
      pages: [],
      transcripts: [],
    };
    expect(() => applyDelta(baseSnapshot(), delta)).toThrow();
  });

  it('空条目按同一口径保留', () => {
    const snapshot = baseSnapshot();
    const result = applyDelta(snapshot, {
      volumeId: 'vol-1',
      fromRevision: 1,
      toRevision: 2,
      pages: [],
      transcripts: [
        { kind: 'upsert', entry: { entryId: 'e1', pageId: 'p0001', text: '', empty: true } },
      ],
    });
    expect(result.changedTranscriptEntryIds).toEqual(['e1']);
    expect(result.snapshot.transcripts[0]).toEqual({
      entryId: 'e1',
      pageId: 'p0001',
      text: '',
      empty: true,
    });
  });

  it('不会原地修改旧快照', () => {
    const snapshot = baseSnapshot();
    const before = cloneSnapshot(snapshot);
    applyDelta(snapshot, {
      volumeId: 'vol-1',
      fromRevision: 1,
      toRevision: 2,
      pages: [],
      transcripts: [
        { kind: 'upsert', entry: { entryId: 'e1', pageId: 'p0001', text: 'ث', empty: false } },
      ],
    });
    expect(snapshot).toEqual(before);
  });
});

describe('adjacentExistingPage', () => {
  it('当前页仍存在时保持停留', () => {
    const snapshot = baseSnapshot();
    const next = adjacentExistingPage(snapshot, [], 'p0002');
    expect(next?.pageId).toBe('p0002');
  });

  it('当前页被删除时转到 ordinal 最近的现存页', () => {
    const snapshot = baseSnapshot();
    const afterRemoval: VolumeSnapshot = {
      ...snapshot,
      pages: snapshot.pages.filter((page) => page.pageId !== 'p0002'),
    };
    const next = adjacentExistingPage(afterRemoval, ['p0002'], 'p0002');
    expect(['p0001', 'p0003']).toContain(next?.pageId);
  });

  it('单页卷宗删除唯一页时返回 null', () => {
    const snapshot: VolumeSnapshot = {
      volumeId: 'v',
      revision: 1,
      pages: [],
      transcripts: [],
    };
    expect(adjacentExistingPage(snapshot, ['p0001'], 'p0001')).toBeNull();
  });
});
