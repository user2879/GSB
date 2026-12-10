export interface KeyDefinition {
  id: string;
  label: string;
  options: string[];
  singleton?: boolean;
}

export interface SpeciesImage {
  path: string;
  version: string;
  mediaType: 'image/jpeg' | 'image/webp';
  bytes: number;
}

export interface Species {
  id: string;
  name: string;
  keys: Record<string, string>;
  image: SpeciesImage | null;
  offlineDescription: string;
}

export interface CatalogDocument {
  catalogId: string;
  revision: string;
  generatedAt: string;
  keySchema: KeyDefinition[];
  species: Species[];
  meta: {
    speciesCount: number;
    imageResourceCount: number;
    noImageCount: number;
    singletonKeys: string[];
  };
}

export interface ManifestResource {
  id: string;
  kind: 'image' | 'catalog';
  path: string;
  version: string;
  mediaType: string;
  bytes: number;
  speciesIds?: string[];
}

export interface CacheManifest {
  catalogId: string;
  revision: string;
  cacheName: string;
  generatedAt: string;
  resources: ManifestResource[];
}

export type CardImageState = 'pending' | 'loaded' | 'missing' | 'unavailable';
export type ViewerImageState = CardImageState | 'closed';

export interface FilterSample {
  keyId: string;
  value: string;
  startedAt: number;
  stableMs: number;
}

export interface ViewerSample {
  speciesId: string;
  startedAt: number;
  durationMs: number;
  imageState: ViewerImageState;
}

export interface AtlasMetrics {
  initialReadyAt: number;
  renderedRowCount: number;
  filters: FilterSample[];
  viewerOpens: ViewerSample[];
  viewerCloses: ViewerSample[];
}

export interface OfflineReadiness {
  ok: boolean;
  cacheName: string;
  cached: number;
  missing: string[];
}

export interface AtlasApi {
  ready: true;
  document: CatalogDocument;
  manifest: CacheManifest;
  readonly filtered: Species[];
  offlineReady: Promise<OfflineReadiness>;
  getMetrics: () => AtlasMetrics;
  resetFilters: () => Promise<FilterSample | null>;
  setFilter: (keyId: string, value: string) => Promise<FilterSample | null>;
  openViewer: (speciesId: string) => Promise<ViewerSample>;
  closeViewer: () => Promise<ViewerSample>;
}

declare global {
  interface Window {
    __atlas: AtlasApi;
  }
}
