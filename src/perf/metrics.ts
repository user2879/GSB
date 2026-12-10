export interface PerfSummary {
  drop: LatencySummary;
  color: LatencySummary;
  longTasks: LongTaskInfo[];
  longTaskMaxMs: number;
  cls: number;
  ttiMs: number | null;
  visibleFixturesAtTti: number | null;
  fcpMs: number | null;
}

export interface LatencySummary {
  count: number;
  p95: number;
}

interface LongTaskInfo {
  start: number;
  duration: number;
}

class LatencyStat {
  private samples: number[] = [];

  record(ms: number): void {
    this.samples.push(ms);
  }

  get count(): number {
    return this.samples.length;
  }

  percentile(p: number): number {
    if (this.samples.length === 0) return 0;
    const sorted = [...this.samples].sort((a, b) => a - b);
    const index = Math.min(sorted.length - 1, Math.ceil((p / 100) * sorted.length) - 1);
    return sorted[Math.max(0, index)];
  }

  get p95(): number {
    return this.percentile(95);
  }
}

export class Metrics {
  readonly dropLatency = new LatencyStat();
  readonly colorLatency = new LatencyStat();
  private longTaskList: LongTaskInfo[] = [];
  private clsValue = 0;
  ttiMs: number | null = null;
  visibleFixturesAtTti: number | null = null;
  fcpMs: number | null = null;
  private clsObserver: PerformanceObserver | null = null;
  private longTaskObserver: PerformanceObserver | null = null;

  install(): void {
    if (typeof PerformanceObserver === 'undefined') return;
    try {
      this.longTaskObserver = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          this.longTaskList.push({ start: entry.startTime, duration: entry.duration });
        }
      });
      this.longTaskObserver.observe({ entryTypes: ['longtask'] });
    } catch {
      this.longTaskObserver = null;
    }
    try {
      this.clsObserver = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          const layoutShift = entry as PerformanceEntry & { hadRecentInput?: boolean; value?: number };
          if (!layoutShift.hadRecentInput) this.clsValue += layoutShift.value ?? 0;
        }
      });
      this.clsObserver.observe({ entryTypes: ['layout-shift'] });
    } catch {
      this.clsObserver = null;
    }
    try {
      const paint = new PerformanceObserver((list) => {
        for (const entry of list.getEntries()) {
          if (entry.name === 'first-contentful-paint') this.fcpMs = entry.startTime;
        }
      });
      paint.observe({ entryTypes: ['paint'] });
    } catch {
      // 无 paint 观测时忽略
    }
  }

  recordDrop(ms: number): void {
    this.dropLatency.record(ms);
  }

  recordColor(ms: number): void {
    this.colorLatency.record(ms);
  }

  markTti(visibleFixtures: number): void {
    if (this.ttiMs !== null) return;
    this.ttiMs = performance.now();
    this.visibleFixturesAtTti = visibleFixtures;
  }

  summary(): PerfSummary {
    return {
      drop: { count: this.dropLatency.count, p95: this.dropLatency.p95 },
      color: { count: this.colorLatency.count, p95: this.colorLatency.p95 },
      longTasks: this.longTaskList,
      longTaskMaxMs: this.longTaskList.reduce((max, item) => Math.max(max, item.duration), 0),
      cls: this.clsValue,
      ttiMs: this.ttiMs,
      visibleFixturesAtTti: this.visibleFixturesAtTti,
      fcpMs: this.fcpMs,
    };
  }
}

export const metrics = new Metrics();

declare global {
  interface Window {
    __lightingMetrics?: Metrics;
  }
}
