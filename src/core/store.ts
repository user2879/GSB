import { ApiClient } from './api';
import { adjacentExistingPage, applyDelta, cloneSnapshot } from './snapshot';
import { processInChunks, runChunked } from './scheduler';
import type {
  PageEntry,
  SyncState,
  TranscriptEntry,
  VolumeSnapshot,
} from './types';

export interface VolumeView {
  volumeId: string;
  snapshot: VolumeSnapshot | null;
  sync: SyncState;
  currentPageId: string | null;
  removedPageIds: string[];
  addedPageIds: string[];
  lastCheckedAt: number | null;
  checkToken: number;
}

export interface DraftState {
  entryId: string;
  pageId: string;
  text: string;
  dirty: boolean;
}

type Listener = () => void;

export class Store {
  private readonly views = new Map<string, VolumeView>();
  private readonly drafts = new Map<string, DraftState>();
  private readonly listeners = new Set<Listener>();
  private activeVolumeId: string | null = null;

  constructor(private readonly api: ApiClient) {}

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  private emit(): void {
    for (const listener of this.listeners) listener();
  }

  getActiveVolumeId(): string | null {
    return this.activeVolumeId;
  }

  setActiveVolume(volumeId: string): void {
    if (this.activeVolumeId === volumeId) return;
    this.activeVolumeId = volumeId;
    if (!this.views.has(volumeId)) {
      this.views.set(volumeId, {
        volumeId,
        snapshot: null,
        sync: 'checking',
        currentPageId: null,
        removedPageIds: [],
        addedPageIds: [],
        lastCheckedAt: null,
        checkToken: 0,
      });
    }
    this.emit();
  }

  getView(volumeId?: string): VolumeView | undefined {
    const id = volumeId ?? this.activeVolumeId ?? undefined;
    return id ? this.views.get(id) : undefined;
  }

  isChecking(volumeId?: string): boolean {
    return this.getView(volumeId)?.sync === 'checking';
  }

  isPageDeleted(pageId: string, volumeId?: string): boolean {
    const view = this.getView(volumeId);
    if (!view?.snapshot) return false;
    return !view.snapshot.pages.some((page) => page.pageId === pageId);
  }

  getDraft(entryId: string): DraftState | undefined {
    return this.drafts.get(entryId);
  }

  *draftsForVolume(volumeId: string): Iterable<DraftState> {
    const view = this.views.get(volumeId);
    if (!view?.snapshot) return;
    const livePages = new Set(view.snapshot.pages.map((page) => page.pageId));
    for (const draft of this.drafts.values()) {
      if (livePages.has(draft.pageId)) yield draft;
    }
  }

  updateDraft(entryId: string, pageId: string, text: string): void {
    if (this.isChecking()) return;
    if (this.isPageDeleted(pageId)) return;
    const existing = this.drafts.get(entryId);
    const baseline = this.baselineText(entryId);
    this.drafts.set(entryId, {
      entryId,
      pageId,
      text,
      dirty: existing ? existing.dirty || text !== baseline : text !== baseline,
    });
    this.emit();
  }

  private baselineText(entryId: string): string {
    const view = this.getView();
    const entry = view?.snapshot?.transcripts.find((item) => item.entryId === entryId);
    return entry?.text ?? '';
  }

  async loadInitial(volumeId: string): Promise<void> {
    const view = this.ensureView(volumeId);
    const token = view.checkToken;
    view.sync = 'checking';
    this.emit();
    try {
      const snapshot = await this.api.getSnapshot(volumeId);
      if (token !== this.views.get(volumeId)?.checkToken) return;
      await this.installSnapshot(volumeId, snapshot, [], []);
      view.sync = 'synced';
      view.lastCheckedAt = Date.now();
      this.emit();
    } catch (error) {
      if (token === this.views.get(volumeId)?.checkToken) {
        view.sync = 'offline';
        this.emit();
      }
      throw error;
    }
  }

  private ensureView(volumeId: string): VolumeView {
    let view = this.views.get(volumeId);
    if (!view) {
      view = {
        volumeId,
        snapshot: null,
        sync: 'checking',
        currentPageId: null,
        removedPageIds: [],
        addedPageIds: [],
        lastCheckedAt: null,
        checkToken: 0,
      };
      this.views.set(volumeId, view);
    }
    return view;
  }

  async reconcile(volumeId: string): Promise<void> {
    const view = this.ensureView(volumeId);
    if (view.sync === 'checking') return;
    const previous = view.snapshot;
    const token = ++view.checkToken;
    view.sync = 'checking';
    this.emit();

    try {
      if (!previous) {
        await this.loadInitial(volumeId);
        return;
      }
      let delta;
      try {
        delta = await this.api.getDelta(volumeId, previous.revision);
      } catch (error) {
        const snapshot = await this.api.getSnapshot(volumeId);
        if (token !== this.views.get(volumeId)?.checkToken) return;
        const removed = previous.pages
          .filter((page) => !snapshot.pages.some((next) => next.pageId === page.pageId))
          .map((page) => page.pageId);
        const added = snapshot.pages
          .filter((page) => !previous.pages.some((old) => old.pageId === page.pageId))
          .map((page) => page.pageId);
        await this.installSnapshot(volumeId, snapshot, removed, added);
        view.sync = 'synced';
        view.lastCheckedAt = Date.now();
        this.emit();
        return;
      }

      if (token !== this.views.get(volumeId)?.checkToken) return;
      if (!delta) {
        view.sync = 'synced';
        view.lastCheckedAt = Date.now();
        this.emit();
        return;
      }

      const result = applyDelta(previous, delta);
      await this.installSnapshot(
        volumeId,
        result.snapshot,
        result.removedPageIds,
        result.addedPageIds,
      );
      view.sync = 'synced';
      view.lastCheckedAt = Date.now();
      this.emit();
    } catch (error) {
      if (token === this.views.get(volumeId)?.checkToken) {
        view.sync = 'offline';
        this.emit();
      }
      throw error;
    }
  }

  private async installSnapshot(
    volumeId: string,
    snapshot: VolumeSnapshot,
    removedPageIds: string[],
    addedPageIds: string[],
  ): Promise<void> {
    const view = this.views.get(volumeId)!;
    const frozen = cloneSnapshot(snapshot);

    await runChunked([
      () => this.pruneDrafts(frozen),
      () => this.resolveCurrentPage(view, frozen, removedPageIds),
      () => {
        view.snapshot = frozen;
        view.removedPageIds = removedPageIds;
        view.addedPageIds = addedPageIds;
      },
    ]);
  }

  private resolveCurrentPage(
    view: VolumeView,
    snapshot: VolumeSnapshot,
    removedPageIds: string[],
  ): void {
    const next = adjacentExistingPage(snapshot, removedPageIds, view.currentPageId);
    view.currentPageId = next?.pageId ?? null;
  }

  private pruneDrafts(snapshot: VolumeSnapshot): void {
    const livePages = new Set(snapshot.pages.map((page) => page.pageId));
    const liveEntries = new Set(snapshot.transcripts.map((entry) => entry.entryId));
    for (const [entryId, draft] of this.drafts) {
      if (!livePages.has(draft.pageId) || !liveEntries.has(entryId)) {
        this.drafts.delete(entryId);
      }
    }
  }

  selectPage(pageId: string): void {
    const view = this.getView();
    if (!view || view.sync === 'checking') return;
    if (!view.snapshot?.pages.some((page) => page.pageId === pageId)) return;
    view.currentPageId = pageId;
    this.emit();
  }

  currentPage(): PageEntry | null {
    const view = this.getView();
    if (!view?.snapshot || !view.currentPageId) return null;
    return view.snapshot.pages.find((page) => page.pageId === view.currentPageId) ?? null;
  }

  transcriptsForCurrentPage(): TranscriptEntry[] {
    const view = this.getView();
    const pageId = view?.currentPageId;
    if (!view?.snapshot || !pageId) return [];
    return view.snapshot.transcripts.filter((entry) => entry.pageId === pageId);
  }

  async submitDraft(entryId: string): Promise<void> {
    const view = this.getView();
    const draft = this.drafts.get(entryId);
    if (!view?.snapshot || !draft) return;
    if (this.isPageDeleted(draft.pageId)) {
      throw new Error('目标影像页已删除，禁止登记到已撤销页');
    }
    if (view.sync === 'checking') {
      throw new Error('核对修订期间禁止提交转写');
    }
    const revision = view.snapshot.revision;
    const accepted = await this.api.submitTranscript(
      view.volumeId,
      revision,
      draft.pageId,
      entryId,
      draft.text,
    );
    if (accepted.revision !== view.snapshot.revision) {
      await this.reconcile(view.volumeId);
    } else {
      const entry = view.snapshot.transcripts.find((item) => item.entryId === entryId);
      if (entry) {
        entry.text = draft.text;
        entry.empty = draft.text.trim().length === 0;
      }
      draft.dirty = false;
      this.emit();
    }
  }

  async buildPageIndexes(pages: readonly PageEntry[]): Promise<Map<string, PageEntry>> {
    const map = new Map<string, PageEntry>();
    await processInChunks(pages, (page) => {
      map.set(page.pageId, page);
    });
    return map;
  }
}
