import {
  documentSignature,
  resolveManuscript,
  type DocSignature,
} from '../core/layout';
import type { BrailleManuscript, ResolvedManuscript } from '../core/types';
import { fetchPublicJson, loadWhitelist } from '../core/public-resources';

export interface ManifestDoc {
  docId: string;
  title: string;
  file: string;
  bytes: number;
  band: 'le128' | '128-512' | 'over-512';
  tags: string[];
  batch: boolean;
  group: 'feature' | 'batch';
  units: number;
  declarations: number;
  annotations: number;
  gridRows: number;
  gridCols: number;
}

export interface CorpusManifest {
  schema: string;
  seed: number;
  count: number;
  featureCount: number;
  batchCount: number;
  batchTotalBytes: number;
  totalBytes: number;
  defaultDocId: string;
  batchDocIds: string[];
  docs: ManifestDoc[];
}

export type Route = { name: 'doc'; docId: string } | { name: 'batch' };

export interface LoadedDoc {
  doc: BrailleManuscript;
  resolved: ResolvedManuscript;
  signature: DocSignature;
  fetchMs: number;
  resolveMs: number;
}

export interface BatchDocResult {
  docId: string;
  ok: boolean;
  error?: string;
  units?: number;
  cells?: number;
  conflicts?: number;
  annotations?: number;
  signature?: DocSignature;
}

export interface BatchRunReport {
  total: number;
  okCount: number;
  errorDocs: string[];
  results: BatchDocResult[];
  durationMs: number;
}

export interface AppState {
  route: Route;
  manifest: CorpusManifest | null;
  manifestError: string | null;
  current: LoadedDoc | null;
  loadingDocId: string | null;
  docError: string | null;
  selectedKey: string | null;
  batchReport: BatchRunReport | null;
  batchRunning: boolean;
  batchProgress: { done: number; total: number } | null;
  firstReadableMs: number | null;
  batchInteractiveMs: number | null;
}

type Listener = () => void;

function parseHash(): Route {
  const hash = window.location.hash.replace(/^#/, '');
  const docMatch = hash.match(/^\/?doc\/([^/?#]+)/);
  if (docMatch) return { name: 'doc', docId: decodeURIComponent(docMatch[1]) };
  if (hash === '/batch' || hash.startsWith('/batch')) return { name: 'batch' };
  return { name: 'doc', docId: '' };
}

export function docHash(docId: string): string {
  return `#/doc/${encodeURIComponent(docId)}`;
}

export const BATCH_HASH = '#/batch';

class DocController {
  private state: AppState = {
    route: parseHash(),
    manifest: null,
    manifestError: null,
    current: null,
    loadingDocId: null,
    docError: null,
    selectedKey: null,
    batchReport: null,
    batchRunning: false,
    batchProgress: null,
    firstReadableMs: null,
    batchInteractiveMs: null,
  };

  private listeners = new Set<Listener>();
  private initStarted = false;

  subscribe = (listener: Listener): (() => void) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  getSnapshot = (): AppState => this.state;

  private set(patch: Partial<AppState>): void {
    this.state = { ...this.state, ...patch };
    for (const listener of this.listeners) listener();
  }

  waitForRender(): Promise<void> {
    return new Promise((resolve) => {
      requestAnimationFrame(() => requestAnimationFrame(() => resolve()));
    });
  }

  async init(): Promise<void> {
    if (this.initStarted) return;
    this.initStarted = true;
    window.addEventListener('hashchange', () => {
      const route = parseHash();
      this.set({ route, selectedKey: null, docError: null, firstReadableMs: null });
      if (route.name === 'doc' && route.docId) void this.openDoc(route.docId);
    });
    try {
      const [manifest] = await Promise.all([
        fetchPublicJson<CorpusManifest>('data/manifest.json'),
        loadWhitelist(),
      ]);
      this.set({ manifest });
      const route = this.state.route;
      if (route.name === 'doc' && route.docId) {
        await this.openDoc(route.docId);
      } else if (route.name === 'doc' && !route.docId) {
        const defaultId = manifest.defaultDocId;
        window.history.replaceState(null, '', docHash(defaultId));
        this.set({ route: { name: 'doc', docId: defaultId } });
        await this.openDoc(defaultId);
      }
    } catch (error) {
      this.set({ manifestError: error instanceof Error ? error.message : String(error) });
    }
  }

  async openDoc(docId: string): Promise<LoadedDoc> {
    this.set({ loadingDocId: docId, docError: null });
    const fetchStart = performance.now();
    const doc = await fetchPublicJson<BrailleManuscript>(`data/manuscripts/${encodeURIComponent(docId)}.json`);
    const fetchMs = performance.now() - fetchStart;
    const resolveStart = performance.now();
    const resolved = resolveManuscript(doc);
    const resolveMs = performance.now() - resolveStart;
    const signature = documentSignature(resolved);
    const loaded: LoadedDoc = { doc, resolved, signature, fetchMs, resolveMs };
    const firstContent = resolved.cells.find((cell) => !cell.empty || cell.annotations.length > 0);
    this.set({
      current: loaded,
      loadingDocId: null,
      selectedKey: firstContent?.key ?? resolved.cells[0]?.key ?? null,
      firstReadableMs: null,
    });
    await this.waitForRender();
    return loaded;
  }

  selectCell(key: string): void {
    if (this.state.selectedKey !== key) this.set({ selectedKey: key });
  }

  markFirstReadable(ms: number): void {
    if (this.state.firstReadableMs === null) this.set({ firstReadableMs: ms });
  }

  markBatchInteractive(ms: number): void {
    if (this.state.batchInteractiveMs === null) this.set({ batchInteractiveMs: ms });
  }

  navigateDoc(docId: string): void {
    if (window.location.hash !== docHash(docId)) {
      window.location.hash = docHash(docId);
    } else {
      this.set({ route: { name: 'doc', docId } });
      void this.openDoc(docId);
    }
  }

  navigateBatch(): void {
    if (window.location.hash !== BATCH_HASH) window.location.hash = BATCH_HASH;
    else this.set({ route: { name: 'batch' } });
  }

  async runBatch(): Promise<BatchRunReport> {
    const manifest = this.state.manifest;
    if (!manifest) throw new Error('manifest not loaded');
    this.set({ batchRunning: true, batchReport: null, batchProgress: { done: 0, total: manifest.batchDocIds.length } });
    const started = performance.now();
    const results: BatchDocResult[] = [];
    for (let index = 0; index < manifest.batchDocIds.length; index += 1) {
      const docId = manifest.batchDocIds[index];
      try {
        const loaded = await this.openDoc(docId);
        results.push({
          docId,
          ok: loaded.resolved.unboundAnnotations.length === 0 && loaded.resolved.warnings.every((w) => w.code !== 'missing-unit'),
          units: loaded.resolved.stats.unitCount,
          cells: loaded.resolved.stats.cellCount,
          conflicts: loaded.resolved.stats.conflictCellCount,
          annotations: loaded.resolved.stats.annotationCount,
          signature: loaded.signature,
        });
      } catch (error) {
        results.push({ docId, ok: false, error: error instanceof Error ? error.message : String(error) });
      }
      this.set({ batchProgress: { done: index + 1, total: manifest.batchDocIds.length } });
    }
    const report: BatchRunReport = {
      total: results.length,
      okCount: results.filter((item) => item.ok).length,
      errorDocs: results.filter((item) => !item.ok).map((item) => item.docId),
      results,
      durationMs: performance.now() - started,
    };
    this.set({ batchRunning: false, batchReport: report });
    return report;
  }
}

export const controller = new DocController();
