import { describe, expect, it, vi } from 'vitest';
import { ApiClient } from '../../src/core/api';
import { Store } from '../../src/core/store';
import type { VolumeDelta, VolumeSnapshot } from '../../src/core/types';

function snapshot(revision = 1): VolumeSnapshot {
  return {
    volumeId: 'vol-x',
    revision,
    pages: [
      { pageId: 'p0001', ordinal: 1, imageId: 'i1', width: 800, height: 1100, bytes: 120_000 },
      { pageId: 'p0002', ordinal: 2, imageId: 'i2', width: 800, height: 1100, bytes: 130_000 },
      { pageId: 'p0003', ordinal: 3, imageId: 'i3', width: 800, height: 1100, bytes: 140_000 },
    ],
    transcripts: [
      { entryId: 'e1', pageId: 'p0001', text: '旧文本', empty: false },
      { entryId: 'e2', pageId: 'p0002', text: '', empty: true },
    ],
  };
}

function mockApi(): { api: ApiClient; delta: ReturnType<typeof vi.fn>; snap: ReturnType<typeof vi.fn>; submit: ReturnType<typeof vi.fn> } {
  const api = {
    getSnapshot: vi.fn(),
    getDelta: vi.fn(),
    submitTranscript: vi.fn(),
    imageUrl: vi.fn((volumeId: string, imageId: string) => `/api/volumes/${volumeId}/images/${imageId}`),
    subscribe: vi.fn(() => () => undefined),
    listVolumes: vi.fn(),
  } as unknown as ApiClient;
  return {
    api,
    delta: api.getDelta as unknown as ReturnType<typeof vi.fn>,
    snap: api.getSnapshot as unknown as ReturnType<typeof vi.fn>,
    submit: api.submitTranscript as unknown as ReturnType<typeof vi.fn>,
  };
}

describe('Store 协调流程', () => {
  it('重新可见且无修订时保持 synced，不替换快照', async () => {
    const { api, delta, snap } = mockApi();
    snap.mockResolvedValue(snapshot(1));
    const store = new Store(api);
    store.setActiveVolume('vol-x');
    await store.loadInitial('vol-x');
    delta.mockResolvedValue(null);
    await store.reconcile('vol-x');
    const view = store.getView()!;
    expect(view.sync).toBe('synced');
    expect(view.snapshot?.revision).toBe(1);
  });

  it('增量修订后呈现新修订号、新转写文本，且零遗漏零过期', async () => {
    const { api, delta, snap } = mockApi();
    snap.mockResolvedValue(snapshot(1));
    const store = new Store(api);
    store.setActiveVolume('vol-x');
    await store.loadInitial('vol-x');
    const change: VolumeDelta = {
      volumeId: 'vol-x',
      fromRevision: 1,
      toRevision: 2,
      pages: [],
      transcripts: [
        { kind: 'upsert', entry: { entryId: 'e1', pageId: 'p0001', text: '新文本', empty: false } },
      ],
    };
    delta.mockResolvedValue(change);
    await store.reconcile('vol-x');
    const view = store.getView()!;
    expect(view.snapshot?.revision).toBe(2);
    expect(view.snapshot?.transcripts.find((entry) => entry.entryId === 'e1')?.text).toBe('新文本');
    expect(view.sync).toBe('synced');
  });

  it('删除当前页后自动转到相邻现存页并记录处置结果', async () => {
    const { api, delta, snap } = mockApi();
    snap.mockResolvedValue(snapshot(1));
    const store = new Store(api);
    store.setActiveVolume('vol-x');
    await store.loadInitial('vol-x');
    store.selectPage('p0002');
    delta.mockResolvedValue({
      volumeId: 'vol-x',
      fromRevision: 1,
      toRevision: 3,
      pages: [
        { kind: 'remove', pageId: 'p0002' },
        { kind: 'upsert', page: { pageId: 'p0004', ordinal: 4, imageId: 'i4', width: 800, height: 1100, bytes: 150_000 } },
      ],
      transcripts: [{ kind: 'remove', entryId: 'e2' }],
    } satisfies VolumeDelta);
    await store.reconcile('vol-x');
    const view = store.getView()!;
    expect(view.removedPageIds).toContain('p0002');
    expect(view.addedPageIds).toContain('p0004');
    expect(['p0001', 'p0003']).toContain(view.currentPageId);
    expect(store.currentPage()?.pageId).toBe(view.currentPageId);
  });

  it('核对期间禁止修改草稿与提交，防止登记到已删除页', async () => {
    const { api, snap } = mockApi();
    let release: (value: VolumeSnapshot) => void = () => undefined;
    snap.mockImplementation(
      () => new Promise<VolumeSnapshot>((resolve) => { release = resolve; }),
    );
    const store = new Store(api);
    store.setActiveVolume('vol-x');
    const pending = store.loadInitial('vol-x');
    expect(store.isChecking()).toBe(true);
    store.updateDraft('e1', 'p0001', '核对中输入');
    expect(store.getDraft('e1')).toBeUndefined();
    release(snapshot(1));
    await pending;
    store.updateDraft('e1', 'p0001', '核对后输入');
    expect(store.getDraft('e1')?.text).toBe('核对后输入');
  });

  it('已删除页的草稿被剪枝，且对已删除页的更新与提交全部被拦截', async () => {
    const { api, delta, snap, submit } = mockApi();
    snap.mockResolvedValue(snapshot(1));
    const store = new Store(api);
    store.setActiveVolume('vol-x');
    await store.loadInitial('vol-x');
    store.selectPage('p0001');
    store.updateDraft('e1', 'p0001', '整理员输入');
    expect(store.getDraft('e1')?.text).toBe('整理员输入');
    delta.mockResolvedValue({
      volumeId: 'vol-x',
      fromRevision: 1,
      toRevision: 2,
      pages: [{ kind: 'remove', pageId: 'p0001' }],
      transcripts: [{ kind: 'remove', entryId: 'e1' }],
    } satisfies VolumeDelta);
    await store.reconcile('vol-x');
    expect(store.isPageDeleted('p0001')).toBe(true);
    expect(store.getDraft('e1')).toBeUndefined();
    store.updateDraft('e1', 'p0001', '删除后仍试图录入');
    expect(store.getDraft('e1')).toBeUndefined();
    await expect(store.submitDraft('e1')).resolves.toBeUndefined();
    expect(submit).not.toHaveBeenCalled();
  });
});
