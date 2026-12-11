export type CacheStatus = 'pending' | 'ready' | 'missing' | 'error';

export interface PatternState {
  status: CacheStatus;
  svg: string;
}

type CacheListener = (state: PatternState) => void;

function patternBase(): string {
  const params = new URLSearchParams(window.location.search);
  const dataset = params.get('dataset') ?? 'standard';
  return `data/${dataset}`;
}

export class PatternCache {
  private states = new Map<string, PatternState>();
  private listeners = new Map<string, Set<CacheListener>>();
  private delayMs = 0;

  constructor(knownMissing: Set<string>) {
    this.knownMissing = knownMissing;
    const params = new URLSearchParams(window.location.search);
    const delay = Number(params.get('patternDelay') ?? '0');
    this.delayMs = Number.isFinite(delay) && delay > 0 ? delay : 0;
  }

  private knownMissing: Set<string>;

  resolve(symbolId: string, patternFile: string | null): PatternState {
    if (!patternFile || this.knownMissing.has(symbolId)) {
      return { status: 'missing', svg: '' };
    }
    return this.states.get(patternFile) ?? { status: 'pending', svg: '' };
  }

  subscribe(symbolId: string, patternFile: string | null, listener: CacheListener): () => void {
    if (!patternFile || this.knownMissing.has(symbolId)) {
      listener({ status: 'missing', svg: '' });
      return () => undefined;
    }
    let set = this.listeners.get(patternFile);
    if (!set) {
      set = new Set();
      this.listeners.set(patternFile, set);
    }
    set.add(listener);
    const current = this.states.get(patternFile);
    if (current) listener(current);
    else this.load(patternFile);
    return () => set?.delete(listener);
  }

  private load(patternFile: string): void {
    const finish = (state: PatternState): void => {
      this.states.set(patternFile, state);
      this.listeners.get(patternFile)?.forEach((listener) => listener(state));
    };
    fetch(`${patternBase()}/${patternFile}`)
      .then((response) => {
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        return response.text();
      })
      .then((svg) => {
        if (!svg.includes('<svg')) throw new Error('bad svg');
        const deliver = (): void => finish({ status: 'ready', svg });
        if (this.delayMs > 0) window.setTimeout(deliver, this.delayMs);
        else deliver();
      })
      .catch(() => finish({ status: 'error', svg: '' }));
  }
}
