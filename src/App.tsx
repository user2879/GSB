import { useSyncExternalStore, useEffect, useMemo } from 'react';
import { controller } from './app/controller';
import { installInspector } from './app/inspector';
import { Toolbar } from './app/components/Toolbar';
import { BrailleGrid } from './app/components/BrailleGrid';
import { ReviewPanel } from './app/components/ReviewPanel';
import { BatchView } from './app/components/BatchView';

export default function App() {
  const state = useSyncExternalStore(controller.subscribe, controller.getSnapshot);

  useEffect(() => {
    installInspector();
    void controller.init();
  }, []);

  const dotById = useMemo(() => {
    const map = new Map<string, import('./core/types').DotBlock>();
    for (const block of state.current?.doc.dotBlocks ?? []) map.set(block.unitId, block);
    return map;
  }, [state.current]);

  return (
    <div className="app-shell">
      <Toolbar state={state} />
      <main className="page-main">
        {state.manifestError ? (
          <div className="error-banner" role="alert">
            语料清单载入失败：{state.manifestError}。请通过本地静态服务访问公开产物（不要直接以 file:// 打开）。
          </div>
        ) : null}

        {state.route.name === 'batch' ? (
          <BatchView state={state} />
        ) : state.current ? (
          <>
            <div className="doc-head" data-doc-head={state.current.doc.docId}>
              <h1>{state.current.doc.title}</h1>
              <span className="doc-meta">稿号 {state.current.doc.docId}{state.current.doc.pressNo ? ` · ${state.current.doc.pressNo}` : ''}</span>
              <span className="tag-row">
                {state.manifest?.docs.find((doc) => doc.docId === state.current?.doc.docId)?.tags.map((tag) => (
                  <span className="tag" key={tag}>{tag}</span>
                ))}
              </span>
            </div>
            {state.docError ? <div className="error-banner" role="alert">稿件载入失败：{state.docError}</div> : null}
            <BrailleGrid
              resolved={state.current.resolved}
              selectedKey={state.selectedKey}
              onSelect={(key) => controller.selectCell(key)}
              dotById={dotById}
            />
            <ReviewPanel
              resolved={state.current.resolved}
              selectedKey={state.selectedKey}
              dotById={dotById}
            />
          </>
        ) : (
          <div className="status-banner" data-loading-doc={state.loadingDocId ?? 'boot'}>
            {state.loadingDocId ? `正在排版 ${state.loadingDocId} …` : '正在载入盲文校对稿语料…'}
          </div>
        )}
      </main>
      <footer className="page-footer">
        <span>公开页面仅托管白名单点阵字形与校对稿数据；调试映射、源目录清单与 sourcemap 不进入公开产物。</span>
        <span>归属裁决：行列标注 &gt; 跨行跨列声明 &gt; 合并声明 &gt; 校对复核 &gt; 旧稿导入；同级按声明序号。</span>
        <span>窄视口下表格横向滚动，单元归属与几何偏移保持稳定。</span>
      </footer>
    </div>
  );
}
