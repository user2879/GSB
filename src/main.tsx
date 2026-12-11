import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import { App } from './App';
import { InputBus } from './core/bus';
import { PatternCache } from './core/patternCache';
import { ViewStore, WorkbenchStore } from './core/store';
import type { MapData, PrebootCommand } from './core/types';
import './styles.css';

declare global {
  interface Window {
    __preboot: PrebootCommand[];
    __prebootReady: boolean;
    __tactileMap?: Record<string, unknown>;
  }
}

function datasetName(): string {
  return new URLSearchParams(window.location.search).get('dataset') ?? 'standard';
}

async function boot(): Promise<void> {
  performance.mark('app-boot-start');
  const response = await fetch(`data/${datasetName()}/map.json`);
  const data = (await response.json()) as MapData;

  const firstLayer = data.layers[0];
  const preboot = window.__preboot ?? [];
  const switchCommand = preboot.find(
    (command): command is { __type: 'switchLayer'; layerId: string } =>
      '__type' in command && command.__type === 'switchLayer',
  );
  const initialLayer = switchCommand?.layerId ?? firstLayer.id;

  const store = new WorkbenchStore(data.placements);
  const view = new ViewStore(initialLayer);
  const bus = new InputBus();
  const knownMissing = new Set(
    data.symbols.filter((symbol) => symbol.patternFile === null).map((symbol) => symbol.id),
  );
  const cache = new PatternCache(knownMissing);

  createRoot(document.getElementById('root')!).render(
    <StrictMode>
      <App data={data} store={store} view={view} bus={bus} cache={cache} />
    </StrictMode>,
  );
}

boot().catch((error) => {
  const root = document.getElementById('root');
  if (root) root.textContent = `资料加载失败：${String(error)}`;
});
