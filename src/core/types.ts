export interface PageEntry {
  pageId: string;
  ordinal: number;
  imageId: string;
  width: number;
  height: number;
  bytes: number;
}

export interface TranscriptEntry {
  entryId: string;
  pageId: string;
  text: string;
  empty: boolean;
}

export interface VolumeSnapshot {
  volumeId: string;
  revision: number;
  pages: PageEntry[];
  transcripts: TranscriptEntry[];
}

export interface PageRef {
  pageId: string;
  ordinal: number;
  imageId: string;
  width: number;
  height: number;
  bytes: number;
}

export interface TranscriptRef {
  entryId: string;
  pageId: string;
  text: string;
  empty: boolean;
}

export type DeltaKind = 'upsert' | 'remove';

export interface PageDelta {
  kind: DeltaKind;
  page?: PageRef;
  pageId?: string;
}

export interface TranscriptDelta {
  kind: DeltaKind;
  entry?: TranscriptRef;
  entryId?: string;
}

export interface VolumeDelta {
  volumeId: string;
  fromRevision: number;
  toRevision: number;
  pages: PageDelta[];
  transcripts: TranscriptDelta[];
}

export interface VolumeMeta {
  volumeId: string;
  title: string;
  revision: number;
  pageCount: number;
}

export type SyncState = 'synced' | 'checking' | 'stale' | 'offline';

export interface ReconcileResult {
  snapshot: VolumeSnapshot;
  removedPageIds: string[];
  addedPageIds: string[];
  changedTranscriptEntryIds: string[];
}

export {};
