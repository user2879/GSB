import type {
  PageEntry,
  ReconcileResult,
  TranscriptEntry,
  VolumeDelta,
  VolumeSnapshot,
} from './types';

function clonePages(pages: PageEntry[]): PageEntry[] {
  return pages.map((p) => ({ ...p }));
}

function cloneTranscripts(entries: TranscriptEntry[]): TranscriptEntry[] {
  return entries.map((t) => ({ ...t }));
}

export function cloneSnapshot(snapshot: VolumeSnapshot): VolumeSnapshot {
  return {
    volumeId: snapshot.volumeId,
    revision: snapshot.revision,
    pages: clonePages(snapshot.pages),
    transcripts: cloneTranscripts(snapshot.transcripts),
  };
}

export function pageIndex(snapshot: VolumeSnapshot): Map<string, PageEntry> {
  const map = new Map<string, PageEntry>();
  for (const page of snapshot.pages) map.set(page.pageId, page);
  return map;
}

export function transcriptIndex(
  snapshot: VolumeSnapshot,
): Map<string, TranscriptEntry> {
  const map = new Map<string, TranscriptEntry>();
  for (const entry of snapshot.transcripts) map.set(entry.entryId, entry);
  return map;
}

export function applyDelta(
  base: VolumeSnapshot,
  delta: VolumeDelta,
): ReconcileResult {
  if (delta.volumeId !== base.volumeId) {
    throw new Error('delta 卷宗不匹配');
  }
  if (delta.fromRevision !== base.revision) {
    throw new Error(
      `delta 基线修订 ${delta.fromRevision} 与当前修订 ${base.revision} 不一致`,
    );
  }

  const snapshot: VolumeSnapshot = {
    volumeId: base.volumeId,
    revision: delta.toRevision,
    pages: clonePages(base.pages),
    transcripts: cloneTranscripts(base.transcripts),
  };

  const removedPageIds: string[] = [];
  const addedPageIds: string[] = [];
  const changedTranscriptEntryIds: string[] = [];

  const pagesById = pageIndex(snapshot);
  for (const change of delta.pages) {
    if (change.kind === 'remove') {
      const pageId = change.pageId!;
      if (pagesById.has(pageId)) {
        pagesById.delete(pageId);
        removedPageIds.push(pageId);
      }
    } else {
      const page = change.page!;
      const existed = pagesById.has(page.pageId);
      pagesById.set(page.pageId, { ...page });
      if (!existed) addedPageIds.push(page.pageId);
    }
  }

  const nextPages = [...pagesById.values()].sort((a, b) => {
    if (a.ordinal !== b.ordinal) return a.ordinal - b.ordinal;
    return a.pageId < b.pageId ? -1 : 1;
  });
  snapshot.pages = nextPages;

  const entriesById = transcriptIndex(snapshot);
  for (const change of delta.transcripts) {
    if (change.kind === 'remove') {
      const entryId = change.entryId!;
      if (entriesById.has(entryId)) {
        entriesById.delete(entryId);
        changedTranscriptEntryIds.push(entryId);
      }
    } else {
      const entry = change.entry!;
      const existed = entriesById.has(entry.entryId);
      const previous = entriesById.get(entry.entryId);
      entriesById.set(entry.entryId, { ...entry });
      if (!existed || previous?.text !== entry.text || previous?.empty !== entry.empty) {
        changedTranscriptEntryIds.push(entry.entryId);
      }
    }
  }
  snapshot.transcripts = [...entriesById.values()];

  return { snapshot, removedPageIds, addedPageIds, changedTranscriptEntryIds };
}

export function adjacentExistingPage(
  snapshot: VolumeSnapshot,
  removedPageIds: string[],
  preferredPageId: string | null,
): PageEntry | null {
  if (snapshot.pages.length === 0) return null;
  if (preferredPageId) {
    const keep = snapshot.pages.find((p) => p.pageId === preferredPageId);
    if (keep) return keep;
  }
  const removed = new Set(removedPageIds);
  const fallbackOrdinal = Number(preferredPageId?.replace(/\D/g, ''));
  let nearest: PageEntry | null = null;
  let bestDistance = Number.POSITIVE_INFINITY;
  for (const page of snapshot.pages) {
    if (removed.has(page.pageId)) continue;
    const distance = preferredPageId
      ? Number.isFinite(fallbackOrdinal)
        ? Math.abs(fallbackOrdinal - page.ordinal)
        : ordinalDistance(snapshot, preferredPageId, page.pageId)
      : 0;
    if (distance < bestDistance) {
      bestDistance = distance;
      nearest = page;
    }
  }
  return nearest ?? snapshot.pages[0];
}

function ordinalDistance(
  snapshot: VolumeSnapshot,
  fromPageId: string,
  toPageId: string,
): number {
  const from = snapshot.pages.find((p) => p.pageId === fromPageId);
  const to = snapshot.pages.find((p) => p.pageId === toPageId);
  if (!from || !to) return Number.POSITIVE_INFINITY;
  return Math.abs(from.ordinal - to.ordinal);
}
