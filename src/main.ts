import './styles.css';
import { GraphWorkbench } from './workbench';

declare global {
  interface Window {
    graphWorkbench?: {
      bootAt: number;
      loadGraph: (input: unknown) => Promise<void>;
      selectGraph: (id: string) => Promise<void>;
      getGraphState: () => unknown;
      getNodePositions: () => Array<{ id: string; dataX: number; dataY: number; screenX: number; screenY: number; community: string }>;
      getMetrics: () => unknown;
      getPerformanceReport: () => unknown;
      setFilters: (filter: { types?: string[]; minStrength?: number; maxStrength?: number }) => void;
      selectNode: (id: string) => boolean;
      selectEdge: (id: string) => boolean;
      deleteSelectedEdge: () => boolean;
      undo: () => void;
      redo: () => void;
      fit: () => void;
      focusCommunity: (community: string) => void;
      zoom: (factor: number) => void;
      waitForIdle: () => Promise<void>;
    };
  }
}

const root = document.querySelector<HTMLElement>('#app');
if (!root) throw new Error('Missing #app');
const entry = document.body.dataset.entry === 'view' ? 'view' : 'edit';
const workbench = new GraphWorkbench(root, entry === 'edit');
const bootAt = performance.now();
performance.mark('graph-workbench-boot');

window.graphWorkbench = {
  bootAt,
  loadGraph: (input: unknown) => workbench.loadExternalGraph(input),
  selectGraph: (id: string) => workbench.selectGraphForApi(id),
  getGraphState: () => workbench.getGraphState(),
  getNodePositions: () => workbench.getNodePositions(),
  getMetrics: () => workbench.getMetrics(),
  getPerformanceReport: () => workbench.getPerformanceReport(),
  setFilters: (filter) => workbench.setFilters(filter),
  selectNode: (id) => workbench.selectNodeById(id),
  selectEdge: (id) => workbench.selectEdgeById(id),
  deleteSelectedEdge: () => workbench.deleteSelectedEdge(),
  undo: () => workbench.undoAction(),
  redo: () => workbench.redoAction(),
  fit: () => workbench.fit(),
  focusCommunity: (community) => workbench.focus(community),
  zoom: (factor) => workbench.zoom(factor),
  waitForIdle: () => workbench.waitForIdle()
};

void workbench.boot().catch((error: unknown) => {
  document.body.dataset.ready = 'error';
  const status = document.querySelector('#ready-status');
  if (status) status.textContent = '载入失败';
  console.error(error);
});
