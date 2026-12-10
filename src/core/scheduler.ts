export interface ChunkOptions {
  workMs?: number;
  signal?: AbortSignal;
}

function deadline(workMs: number): number {
  const now =
    typeof performance !== 'undefined' && performance.now
      ? performance.now()
      : Date.now();
  return now + workMs;
}

function timeLeft(until: number): number {
  const now =
    typeof performance !== 'undefined' && performance.now
      ? performance.now()
      : Date.now();
  return until - now;
}

function nextTick(): Promise<void> {
  return new Promise((resolve) => {
    if (typeof requestIdleCallback === 'function') {
      requestIdleCallback(() => resolve(), { timeout: 100 });
    } else {
      setTimeout(resolve, 0);
    }
  });
}

export async function processInChunks<T, R>(
  items: readonly T[],
  process: (item: T, index: number) => R,
  options: ChunkOptions = {},
): Promise<R[]> {
  const workMs = options.workMs ?? 12;
  const results: R[] = new Array(items.length);
  let index = 0;
  while (index < items.length) {
    if (options.signal?.aborted) throw new DOMException('中止', 'AbortError');
    const until = deadline(workMs);
    while (index < items.length && timeLeft(until) > 0) {
      results[index] = process(items[index], index);
      index += 1;
    }
    if (index < items.length) await nextTick();
  }
  return results;
}

export async function runChunked(
  steps: Array<() => void>,
  options: ChunkOptions = {},
): Promise<void> {
  const workMs = options.workMs ?? 12;
  let index = 0;
  while (index < steps.length) {
    if (options.signal?.aborted) throw new DOMException('中止', 'AbortError');
    const until = deadline(workMs);
    while (index < steps.length && timeLeft(until) > 0) {
      steps[index]();
      index += 1;
    }
    if (index < steps.length) await nextTick();
  }
}

export function frame(): Promise<void> {
  return new Promise((resolve) => requestAnimationFrame(() => resolve()));
}
