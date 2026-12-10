import { describe, expect, it } from 'vitest';
import { SubmissionQueue, type QueueEvent } from '../src/core/submission-queue';
import type { SubmissionSnapshot } from '../src/core/types';

function snapshot(id: string): SubmissionSnapshot {
  return {
    annotationId: id,
    fields: [
      { name: 'annotationId', value: id },
      { name: 'description', value: '' },
      { name: 'sourceUrl', value: 'https://assets.mural-archive.example/a.jpg' },
      { name: 'reviewerSignature', value: '复核人：测试' },
    ],
    target: 'http://127.0.0.1:4173/api/registry',
    idempotencyKey: `mural-annotation:${id}`,
  };
}

describe('限并发提交队列', () => {
  it('同时最多 8 条在途，其余保持等待且完成数不丢失', async () => {
    const resolvers: Array<() => void> = [];
    const events: QueueEvent[] = [];
    const queue = new SubmissionQueue({
      maxConcurrent: 8,
      transport: () => new Promise<Response>((resolve) => {
        resolvers.push(() => resolve(new Response('{}', { status: 201 })));
      }),
      onEvent: (event) => events.push(event),
    });

    for (let index = 0; index < 12; index += 1) queue.enqueue(snapshot(`NOTE-${index}`));
    expect(queue.activeCount).toBe(8);
    expect(queue.pendingCount).toBe(4);
    expect(events.filter((event) => event.phase === 'inflight')).toHaveLength(8);
    expect(events.filter((event) => event.phase === 'registered')).toHaveLength(0);

    while (resolvers.length > 0) {
      const resolve = resolvers.shift();
      resolve?.();
      await new Promise((done) => setTimeout(done, 0));
    }
    expect(queue.activeCount).toBe(0);
    expect(queue.pendingCount).toBe(0);
    expect(events.filter((event) => event.phase === 'registered')).toHaveLength(12);
  });

  it('失败不会被标记为已登记，并可用同一快照重试', async () => {
    let attempts = 0;
    const events: QueueEvent[] = [];
    const queue = new SubmissionQueue({
      maxConcurrent: 8,
      transport: async () => {
        attempts += 1;
        if (attempts === 1) throw new Error('连接中断');
        return new Response('{}', { status: 201 });
      },
      onEvent: (event) => events.push(event),
    });
    const payload = snapshot('NOTE-RETRY');
    queue.enqueue(payload);
    await new Promise((done) => setTimeout(done, 0));
    expect(events.some((event) => event.phase === 'failed')).toBe(true);
    expect(events.some((event) => event.phase === 'registered')).toBe(false);
    queue.enqueue(payload);
    await new Promise((done) => setTimeout(done, 0));
    expect(events.filter((event) => event.phase === 'registered')).toHaveLength(1);
    expect(payload.idempotencyKey).toBe('mural-annotation:NOTE-RETRY');
  });
});
