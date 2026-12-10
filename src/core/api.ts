import type { VolumeDelta, VolumeMeta, VolumeSnapshot } from './types';

export interface ApiOptions {
  base?: string;
  fetchImpl?: typeof fetch;
}

export class ApiError extends Error {
  constructor(
    message: string,
    readonly status: number,
  ) {
    super(message);
  }
}

export class ApiClient {
  private readonly base: string;
  private readonly fetchImpl: typeof fetch;
  private readonly knownRevisions = new Map<string, number>();

  constructor(options: ApiOptions = {}) {
    this.base = (options.base ?? '/api').replace(/\/$/, '');
    this.fetchImpl = options.fetchImpl ?? fetch.bind(globalThis);
  }

  imageUrl(volumeId: string, imageId: string): string {
    return `${this.base}/volumes/${encodeURIComponent(volumeId)}/images/${encodeURIComponent(imageId)}`;
  }

  private async json<T>(url: string, init?: RequestInit): Promise<T> {
    const response = await this.fetchImpl(url, init);
    if (!response.ok) throw new ApiError(`接口 ${url} 返回 ${response.status}`, response.status);
    return (await response.json()) as T;
  }

  async listVolumes(): Promise<VolumeMeta[]> {
    return this.json<VolumeMeta[]>(`${this.base}/volumes`);
  }

  async getSnapshot(volumeId: string): Promise<VolumeSnapshot> {
    const known = this.knownRevisions.get(volumeId);
    const headers = new Headers();
    if (known !== undefined) headers.set('If-None-Match', `"r${known}"`);
    const response = await this.fetchImpl(
      `${this.base}/volumes/${encodeURIComponent(volumeId)}`,
      { headers },
    );
    if (response.status === 304) {
      throw new ApiError('内容未变化', 304);
    }
    if (!response.ok) {
      throw new ApiError(`快照接口返回 ${response.status}`, response.status);
    }
    const snapshot = (await response.json()) as VolumeSnapshot;
    this.knownRevisions.set(volumeId, snapshot.revision);
    return snapshot;
  }

  async getDelta(volumeId: string, fromRevision: number): Promise<VolumeDelta | null> {
    const response = await this.fetchImpl(
      `${this.base}/volumes/${encodeURIComponent(volumeId)}/delta?from=${fromRevision}`,
    );
    if (response.status === 304) return null;
    if (!response.ok) {
      throw new ApiError(`增量接口返回 ${response.status}`, response.status);
    }
    const delta = (await response.json()) as VolumeDelta;
    this.knownRevisions.set(volumeId, delta.toRevision);
    return delta;
  }

  async submitTranscript(
    volumeId: string,
    revision: number,
    pageId: string,
    entryId: string,
    text: string,
  ): Promise<{ revision: number; entryId: string }> {
    return this.json(`${this.base}/volumes/${encodeURIComponent(volumeId)}/transcripts`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ revision, pageId, entryId, text }),
    });
  }

  subscribe(volumeId: string, onRevision: (revision: number) => void): () => void {
    if (typeof EventSource === 'undefined') return () => undefined;
    const source = new EventSource(
      `${this.base}/volumes/${encodeURIComponent(volumeId)}/events`,
    );
    source.addEventListener('revision', (event: MessageEvent) => {
      try {
        const payload = JSON.parse(event.data) as { revision: number };
        onRevision(payload.revision);
      } catch {
        // 忽略无法解析的事件
      }
    });
    return () => source.close();
  }
}
