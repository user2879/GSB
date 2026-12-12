export interface Thumbnail {
  id: string;
  ordinal: number;
  title: string;
  src: string | null;
  missing: boolean;
  sourceState?: string;
  bytes?: number;
}

export interface Volume {
  id: string;
  sheetNumber: string;
  volumeNumber: string;
  title: string;
  era: string;
  description: string;
  descriptionMissing: boolean;
  thumbnails: Thumbnail[];
}

export interface SheetIndexEntry {
  sheetNumber: string;
  key: string;
  file: string;
  volumeCount: number;
}

export interface CatalogIndex {
  schemaVersion: number;
  title: string;
  volumeCount: number;
  sheetCount: number;
  sheets: SheetIndexEntry[];
  order: Array<{ id: string; sheetNumber: string }>;
}

export interface SheetPayload {
  sheetNumber: string;
  volumes: Volume[];
}

export interface BootstrapData {
  initialVolumes: Volume[];
  indexFile: string;
}

declare global {
  interface Window {
    __COLLECTION_ATLAS_READY__?: { at: number; volumeCount: number };
    __COLLECTION_ATLAS_METRICS__?: {
      initialInteractiveMs?: number;
      firstSearchMs?: number;
      lastRedrawMs?: number;
      lastRedrawAt?: number;
    };
    __COLLECTION_ATLAS__?: {
      search: (sheetNumber: string) => Promise<void>;
      openVolume: (id: string) => Promise<void>;
      currentVolumes: () => Volume[];
    };
  }
}
