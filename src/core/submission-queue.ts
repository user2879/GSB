import type { SubmissionSnapshot } from './types';
import { postSnapshot } from './submission';

export type QueuePhase = 'queued' | 'inflight' | 'registered' | 'failed';

export interface QueueEvent {
  phase: QueuePhase;
  snapshot: SubmissionSnapshot;
  error?: string;
}

export interface SubmissionQueueOptions {
  maxConcurrent?: number;
  transport?: (snapshot: SubmissionSnapshot, signal?: AbortSignal) => Promise<Response>;
  onEvent?: (event: QueueEvent) => void;
  timeoutMs?: number;
}

interface QueueTask {
  snapshot: SubmissionSnapshot;
  sequence: number;
}

export class SubmissionQueue {
  readonly maxConcurrent: number;
  private readonly transport: NonNullable<SubmissionQueueOptions['transport']>;
  private readonly onEvent: NonNullable<SubmissionQueueOptions['onEvent']>;
  private readonly timeoutMs: number;
  private readonly pending: QueueTask[] = [];
  private readonly active = new Map<string, QueueTask>();
  private readonly sequenceById = new Map<string, number>();
  private nextSequence = 1;

  constructor(options: SubmissionQueueOptions = {}) {
    this.maxConcurrent = Math.max(1, options.maxConcurrent ?? 8);
    this.transport = options.transport ?? postSnapshot;
    this.onEvent = options.onEvent ?? (() => undefined);
    this.timeoutMs = options.timeoutMs ?? 20000;
  }

  get activeCount(): number {
    return this.active.size;
  }

  get pendingCount(): number {
    return this.pending.length;
  }

  get inFlightIds(): string[] {
    return [...this.active.keys()];
  }

  get pendingIds(): string[] {
    return this.pending.map((task) => task.snapshot.annotationId);
  }

  enqueue(snapshot: SubmissionSnapshot): boolean {
    if (this.active.has(snapshot.annotationId)) return false;
    if (this.pending.some((task) => task.snapshot.annotationId === snapshot.annotationId)) return false;
    const sequence = this.sequenceById.get(snapshot.annotationId) ?? this.nextSequence++;
    this.sequenceById.set(snapshot.annotationId, sequence);
    this.pending.push({ snapshot, sequence });
    this.pending.sort((left, right) => left.sequence - right.sequence);
    this.onEvent({ phase: 'queued', snapshot });
    this.pump();
    return true;
  }

  private pump(): void {
    while (this.active.size < this.maxConcurrent && this.pending.length > 0) {
      const task = this.pending.shift();
      if (!task) return;
      this.active.set(task.snapshot.annotationId, task);
      this.onEvent({ phase: 'inflight', snapshot: task.snapshot });
      void this.run(task);
    }
  }

  private async run(task: QueueTask): Promise<void> {
    const controller = new AbortController();
    const timer = globalThis.setTimeout(() => controller.abort(), this.timeoutMs);
    try {
      await this.transport(task.snapshot, controller.signal);
      this.onEvent({ phase: 'registered', snapshot: task.snapshot });
    } catch (error) {
      const message = error instanceof Error ? error.message : '登记入口连接中断';
      this.onEvent({ phase: 'failed', snapshot: task.snapshot, error: message });
    } finally {
      globalThis.clearTimeout(timer);
      this.active.delete(task.snapshot.annotationId);
      this.pump();
    }
  }
}
