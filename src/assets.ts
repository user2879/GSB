import type { AssetRecord, AssetState } from './types';
import { resolveAssetUrl } from './data';

interface AssetRequest {
  source: string;
  url: string;
  requestedAt: number;
  completedAt: number;
  bytes: number;
  ok: boolean;
}

export class StaticAssetCache {
  private readonly records = new Map<string, AssetRecord>();
  private readonly pending = new Map<string, Promise<AssetRecord>>();
  private readonly requests: AssetRequest[] = [];

  get(source: string | null | undefined): AssetRecord {
    if (!source) {
      return {
        source: '',
        state: 'missing',
        requestCount: 0,
        responseBytes: 0,
        objectUrl: null,
        error: '',
      };
    }
    return this.records.get(source) ?? {
      source,
      state: 'pending',
      requestCount: 0,
      responseBytes: 0,
      objectUrl: null,
      error: '',
    };
  }

  state(source: string | null | undefined): AssetState {
    return this.get(source).state;
  }

  preload(source: string): Promise<AssetRecord> {
    const existing = this.records.get(source);
    if (existing?.state === 'loaded' || existing?.state === 'missing' || existing?.state === 'error') {
      return Promise.resolve(existing);
    }
    const inFlight = this.pending.get(source);
    if (inFlight) return inFlight;

    this.records.set(source, {
      source,
      state: 'pending',
      requestCount: 1,
      responseBytes: 0,
      objectUrl: null,
      error: '',
    });

    const promise = this.fetchOnce(source).finally(() => this.pending.delete(source));
    this.pending.set(source, promise);
    return promise;
  }

  private async fetchOnce(source: string): Promise<AssetRecord> {
    const url = resolveAssetUrl(source);
    const requestedAt = performance.now();
    try {
      const response = await fetch(url, { cache: 'force-cache' });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      const bytes = await response.arrayBuffer();
      const completedAt = performance.now();
      const objectUrl = URL.createObjectURL(new Blob([bytes], { type: response.headers.get('content-type') ?? 'application/octet-stream' }));
      const record: AssetRecord = {
        source,
        state: 'loaded',
        requestCount: 1,
        responseBytes: bytes.byteLength,
        objectUrl,
        error: '',
      };
      this.records.set(source, record);
      this.requests.push({ source, url, requestedAt, completedAt, bytes: bytes.byteLength, ok: true });

      try {
        const image = new Image();
        image.decoding = 'async';
        image.src = objectUrl;
        await image.decode();
      } catch {
        // The bytes are valid for an <img> in browsers that do not expose SVG decode();
        // the loaded state remains usable and the element still renders from the blob URL.
      }
      return record;
    } catch (error) {
      const completedAt = performance.now();
      const message = error instanceof Error ? error.message : String(error);
      const record: AssetRecord = {
        source,
        state: 'error',
        requestCount: 1,
        responseBytes: 0,
        objectUrl: null,
        error: message,
      };
      this.records.set(source, record);
      this.requests.push({ source, url, requestedAt, completedAt, bytes: 0, ok: false });
      return record;
    }
  }

  preloadMany(sources: Array<string | null | undefined>): Promise<AssetRecord[]> {
    const unique = [...new Set(sources.filter((source): source is string => Boolean(source)))];
    return Promise.all(unique.map((source) => this.preload(source)));
  }

  snapshot(): {
    records: AssetRecord[];
    requestCount: number;
    responseBytes: number;
    repeatRequestCount: number;
    loadedCount: number;
    missingCount: number;
    errorCount: number;
  } {
    const records = [...this.records.values()];
    const sourceCounts = new Map<string, number>();
    for (const request of this.requests) sourceCounts.set(request.source, (sourceCounts.get(request.source) ?? 0) + 1);
    return {
      records,
      requestCount: this.requests.length,
      responseBytes: this.requests.reduce((sum, request) => sum + request.bytes, 0),
      repeatRequestCount: [...sourceCounts.values()].reduce((sum, count) => sum + Math.max(0, count - 1), 0),
      loadedCount: records.filter((record) => record.state === 'loaded').length,
      missingCount: records.filter((record) => record.state === 'missing').length,
      errorCount: records.filter((record) => record.state === 'error').length,
    };
  }
}
