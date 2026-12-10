import type { AppState } from '../controller';
import { controller } from '../controller';

interface ToolbarProps {
  state: AppState;
}

function formatKiB(bytes: number): string {
  return `${(bytes / 1024).toFixed(1)} KiB`;
}

export function Toolbar({ state }: ToolbarProps) {
  const { manifest, route, current } = state;
  const selectedDocId = route.name === 'doc' ? route.docId : current?.doc.docId ?? manifest?.defaultDocId ?? '';
  const stats = current?.resolved.stats;

  const featureDocs = manifest?.docs.filter((doc) => doc.group === 'feature') ?? [];
  const batchDocs = manifest?.docs.filter((doc) => doc.batch) ?? [];

  return (
    <header className="topbar">
      <div className="brand">
        <img className="brand-mark" src="./favicon.svg" alt="" width="34" height="44" />
        <div>
          <div className="brand-title">盲文校对点阵排版复核台</div>
          <div className="brand-sub">印前逐格核对 · 归属/批注/发布范围</div>
        </div>
      </div>

      <div className="toolbar-controls">
        <label className="field-label" htmlFor="doc-select">校对稿</label>
        <select
          id="doc-select"
          className="doc-select"
          value={selectedDocId}
          onChange={(event) => controller.navigateDoc(event.target.value)}
          disabled={!manifest}
        >
          <optgroup label={`基准与形态稿（${featureDocs.length}）`}>
            {featureDocs.map((doc) => (
              <option key={doc.docId} value={doc.docId}>
                {doc.docId} · {doc.title}（{formatKiB(doc.bytes)}）
              </option>
            ))}
          </optgroup>
          <optgroup label={`连续预览批次（${batchDocs.length}）`}>
            {batchDocs.map((doc) => (
              <option key={doc.docId} value={doc.docId}>
                {doc.docId} · {doc.title}（{formatKiB(doc.bytes)}）
              </option>
            ))}
          </optgroup>
        </select>
        <button
          type="button"
          className={route.name === 'batch' ? 'btn btn-primary' : 'btn'}
          onClick={() => controller.navigateBatch()}
        >
          连续预览 100 份
        </button>
        {route.name === 'batch' ? (
          <button type="button" className="btn" onClick={() => controller.navigateDoc(manifest?.defaultDocId ?? 'FEAT-SINGLE-01')}>
            返回表格
          </button>
        ) : null}
      </div>

      <div className="stat-chips" data-stats-bar="1">
        {stats ? (
          <>
            <span className="chip">网格 <strong>{current?.resolved.rows}×{current?.resolved.cols}</strong></span>
            <span className="chip">单元 <strong>{stats.unitCount}</strong></span>
            <span className="chip">格子 <strong>{stats.cellCount}</strong>（声明锚点 {stats.declaredCellCount}）</span>
            <span className="chip">批注 <strong>{stats.annotationCount}</strong></span>
            <span className={stats.conflictCellCount > 0 ? 'chip chip-warn' : 'chip chip-ok'}>
              矛盾格 <strong>{stats.conflictCellCount}</strong> / 矛盾声明 {stats.conflictDeclarationCount}
            </span>
            {stats.orphanAnnotationCount > 0 ? (
              <span className="chip chip-warn">无单元批注格 <strong>{stats.orphanAnnotationCount}</strong></span>
            ) : null}
            {state.docError ? <span className="chip chip-danger">载入失败</span> : <span className="chip chip-ok">解析正常</span>}
          </>
        ) : (
          <span className="chip">正在载入语料…</span>
        )}
      </div>
    </header>
  );
}
