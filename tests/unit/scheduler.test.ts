import { describe, expect, it } from 'vitest';
import { processInChunks, runChunked } from '../../src/core/scheduler';

describe('processInChunks', () => {
  it('按分片处理全部元素且保持顺序', async () => {
    const items = Array.from({ length: 500 }, (_, index) => index);
    const seen: number[] = [];
    const result = await processInChunks(items, (item) => {
      seen.push(item);
      return item * 2;
    }, { workMs: 4 });
    expect(seen).toEqual(items);
    expect(result).toEqual(items.map((item) => item * 2));
  });

  it('收到中止信号时抛出 AbortError', async () => {
    const controller = new AbortController();
    const promise = processInChunks(
      Array.from({ length: 100_000 }, (_, index) => index),
      () => undefined,
      { workMs: 4, signal: controller.signal },
    );
    controller.abort();
    await expect(promise).rejects.toThrow('中止');
  });
});

describe('runChunked', () => {
  it('执行全部步骤', async () => {
    const steps = Array.from({ length: 200 }, () => {
      const calls: number[] = [];
      return () => calls.push(1);
    });
    let count = 0;
    await runChunked(
      Array.from({ length: 200 }, () => () => { count += 1; }),
      { workMs: 4 },
    );
    expect(count).toBe(200);
    expect(steps).toHaveLength(200);
  });
});
