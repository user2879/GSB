import { useEffect, useMemo } from 'react';
import { controller, type AppState } from '../controller';
import { BrailleGrid } from './BrailleGrid';

interface BatchViewProps {
  state: AppState;
}

function formatMiB(bytes: number): string {
  return `${(bytes / 1024 / 1024).toFixed(2)} MiB`;
}

export function BatchView({ state }: BatchViewProps) {
  const { manifest, batchReport, batchRunning, batchProgress, batchInteractiveMs } = state;
  const previewDoc = state.current;
  const previewDotById = useMemo(() => {
    const map = new Map<string, import('../../core/types').DotBlock>();
    for (const block of previewDoc?.doc.dotBlocks ?? []) map.set(block.unitId, block);
    return map;
  }, [previewDoc]);

  useEffect(() => {
    if (!manifest || batchInteractiveMs !== null) return;
    const raf = requestAnimationFrame(() => requestAnimationFrame(() => {
      const ms = performance.now();
      window.__batchInteractiveMs = ms;
      document.documentElement.dataset.batchInteractive = '1';
      controller.markBatchInteractive(ms);
    }));
    return () => cancelAnimationFrame(raf);
  }, [manifest, batchInteractiveMs]);

  if (!manifest) {
    return <div className="status-banner">正在载入批次清单…</div>;
  }

  const progressDone = batchProgress?.done ?? 0;
  const progressTotal = batchProgress?.total ?? manifest.batchCount;
  const percent = progressTotal > 0 ? Math.round((progressDone / progressTotal) * 100) : 0;
  const resultById = new Map((batchReport?.results ?? []).map((item) => [item.docId, item]));

  return (
    <div data-batch-view="1">
      <div className="batch-header">
        <h1 style={{ fontSize: 18, margin: 0 }}>连续预览批次 · {manifest.batchCount} 份</h1>
        <span className="chip">合计 <strong>{formatMiB(manifest.batchTotalBytes)}</strong>（限 20 MiB）</span>
        <button
          type="button"
          className="btn btn-primary"
          disabled={batchRunning}
          onClick={() => { void controller.runBatch(); }}
          data-run-batch="1"
        >
          {batchRunning ? `连续预览中 ${progressDone}/${progressTotal}` : batchReport ? '重新连续预览 100 份' : '开始连续预览 100 份'}
        </button>
        <div className="progress-track" aria-hidden="true">
          <div className="progress-fill" style={{ width: `${percent}%` }} data-batch-progress={percent} />
        </div>
        {batchReport ? (
          <span className={batchReport.errorDocs.length === 0 ? 'chip chip-ok' : 'chip chip-danger'} data-batch-summary="1">
            完成 {batchReport.okCount}/{batchReport.total} 份零异常
            {batchReport.errorDocs.length > 0 ? `；异常：${batchReport.errorDocs.join('、')}` : ''}
            ；耗时 {(batchReport.durationMs / 1000).toFixed(1)}s
          </span>
        ) : null}
      </div>

      <p style={{ fontSize: 12.5, color: 'var(--ink-soft)', margin: '0 0 12px' }}>
        每份稿子独立解析与渲染：单格、极不均衡、合并跨列、空行空列、重复矛盾声明与孤立批注均在批次内逐份核对；
        某一份出现异常会被单独记录，不影响其余稿子。点击卡片可打开该稿表格。
      </p>

      {previewDoc ? (
        <section data-batch-preview="1" style={{ marginBottom: 16 }}>
          <div className="doc-head">
            <h1 style={{ fontSize: 15 }}>连续预览当前稿：{previewDoc.doc.docId} · {previewDoc.doc.title}</h1>
            <span className="doc-meta">
              {batchRunning ? `正在逐份排版（${batchProgress?.done ?? 0}/${batchProgress?.total ?? manifest.batchCount}）` : '批次运行结束，停留在最后一份'}
            </span>
          </div>
          <BrailleGrid
            resolved={previewDoc.resolved}
            selectedKey={state.selectedKey}
            onSelect={(key) => controller.selectCell(key)}
            dotById={previewDotById}
          />
        </section>
      ) : null}

      <div className="batch-grid" data-batch-grid="1">
        {manifest.docs.filter((doc) => doc.batch).map((doc) => {
          const result = resultById.get(doc.docId);
          const cardClass = ['batch-card'];
          if (result) cardClass.push(result.ok ? 'batch-card-ok' : 'batch-card-error');
          return (
            <button
              type="button"
              key={doc.docId}
              className={cardClass.join(' ')}
              data-batch-card={doc.docId}
              data-batch-status={result ? (result.ok ? 'ok' : 'error') : 'pending'}
              onClick={() => controller.navigateDoc(doc.docId)}
            >
              <span className="batch-card-id">{doc.docId}</span>
              <span className="batch-card-title">{doc.title}</span>
              <span className="batch-card-meta">
                <span>{(doc.bytes / 1024).toFixed(1)} KiB</span>
                <span>网格 {doc.gridRows}×{doc.gridCols}</span>
                <span>单元 {doc.units}</span>
                <span>批注 {doc.annotations}</span>
                {result ? <span>{result.ok ? '✔ 归属零异常' : `✖ ${result.error ?? '校验异常'}`}</span> : null}
              </span>
            </button>
          );
        })}
      </div>
    </div>
  );
}
