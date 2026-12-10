import { buildDetachedComment } from '../core/dom-render.js';
import { percentile } from '../core/metrics.js';
import { signatureFromSanitize, sanitizeComment } from '../core/sanitize.js';
import type { AnnotationComment, RenderSignature } from '../core/types.js';

export interface BatchTiming {
  id: string;
  ms: number;
}

export interface BenchmarkReport {
  windowSize: number;
  count: number;
  timings: BatchTiming[];
  p50: number;
  p95: number;
  p99: number;
  max: number;
  totalMs: number;
}

/**
 * 批量提交窗口：按 200 条窗口处理；每条计时覆盖“净化 + IR->DOM 构建”
 * （即批注进入弹窗可读内容的完整渲染工作量），计时在真实浏览器 performance.now 下取得。
 */
export function runBatchBenchmark(
  comments: AnnotationComment[],
  hosts: readonly string[],
  count = 200,
  windowSize = 200,
): BenchmarkReport {
  const selected = comments.slice(0, Math.min(count, comments.length));
  const timings: BatchTiming[] = [];
  const started = performance.now();
  for (let start = 0; start < selected.length; start += windowSize) {
    const window = selected.slice(start, start + windowSize);
    for (const comment of window) {
      const t0 = performance.now();
      const view = buildDetachedComment(comment.source, hosts);
      const t1 = performance.now();
      timings.push({ id: comment.id, ms: t1 - t0 });
      void view;
    }
  }
  const totalMs = performance.now() - started;
  const values = timings.map((item) => item.ms);
  return {
    windowSize,
    count: timings.length,
    timings,
    p50: Number(percentile(values, 0.5).toFixed(4)),
    p95: Number(percentile(values, 0.95).toFixed(4)),
    p99: Number(percentile(values, 0.99).toFixed(4)),
    max: Number(Math.max(...values).toFixed(4)),
    totalMs: Number(totalMs.toFixed(2)),
  };
}

/** 纯 IR 签名（Node/浏览器同构），用于顺序稳定性与指标核算。 */
export function irSignatureFor(comment: AnnotationComment, hosts: readonly string[]): RenderSignature {
  return signatureFromSanitize(sanitizeComment(comment.source, hosts));
}
