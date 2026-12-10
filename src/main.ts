import './styles.css';
import { generateScene, resolveScale } from './data/scene';
import type { SceneData } from './data/types';
import { SceneStore } from './state/store';
import { PreviewRenderer } from './render/preview';
import { DragController } from './interaction/drag';
import { buildFixtureLibrary } from './render/fixtureLibrary';
import { buildColorPicker } from './render/colorPicker';
import { buildCueList } from './render/cueList';
import { buildPositionList } from './render/positionList';
import { buildSearch } from './render/search';
import { metrics, type Metrics } from './perf/metrics';

const params = new URLSearchParams(window.location.search);
const scene: SceneData = generateScene(resolveScale(params.get('scale')));
const store = new SceneStore(scene);

function yieldToMain(): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, 0));
}

async function render(): Promise<PreviewRenderer> {
  const root = document.getElementById('app');
  if (!root) throw new Error('#app root missing');
  root.innerHTML = `
    <header class="app-header">
      <h1>剧场灯光 Cue 预览台</h1>
      <div class="header-meta" data-role="meta"></div>
    </header>
    <main class="app-grid">
      <aside class="side side-left" data-role="left"></aside>
      <section class="preview-wrap" data-role="preview">
        <svg class="preview-svg" data-role="svg"></svg>
      </section>
      <aside class="side side-right" data-role="right"></aside>
    </main>`;

  const meta = root.querySelector('[data-role="meta"]') as HTMLElement;
  meta.textContent = `${scene.positions.length} 灯位 · ${scene.cues.length} Cue · ${scene.fixtures.length} 灯具`;

  const svg = root.querySelector('[data-role="svg"]') as SVGSVGElement;
  const preview = new PreviewRenderer(svg, store);
  const drag = new DragController(store, preview, svg);

  store.subscribe((event) => {
    if (event.type === 'cue') preview.renderCue();
    else if (event.type === 'entry') preview.updateEntry(event.key);
    else if (event.type === 'pending') preview.updatePending();
    else if (event.type === 'selection') preview.updateSelection();
  });

  await preview.mount();
  svg.addEventListener('click', (event) => {
    const positionId = preview.positionFromEvent(event);
    if (positionId === null) return;
    if (store.isEmpty(positionId)) {
      store.select(null);
      return;
    }
    store.select(store.selectedPositionId === positionId ? null : positionId);
  });

  const left = root.querySelector('[data-role="left"]') as HTMLElement;
  left.appendChild(buildCueList(store, () => undefined));
  await yieldToMain();
  left.appendChild(buildPositionList(store));
  await yieldToMain();
  left.appendChild(buildSearch(store));
  const right = root.querySelector('[data-role="right"]') as HTMLElement;
  await yieldToMain();
  right.appendChild(buildFixtureLibrary(scene.fixtures, drag));
  await yieldToMain();
  right.appendChild(buildColorPicker(store, preview));

  return preview;
}

export function markInteractive(preview: PreviewRenderer, root: HTMLElement): void {
  requestAnimationFrame(() => {
    const visible = preview.visibleActiveFixtureCount();
    metrics.markTti(visible);
    root.dataset.ready = 'true';
  });
}

declare global {
  interface Window {
    __lightingMetrics?: Metrics;
    __lightingTest?: {
      store: SceneStore;
      renderer: PreviewRenderer;
      scene: SceneData;
      generateScene: typeof generateScene;
      metrics: Metrics;
    };
  }
}

metrics.install();
window.__lightingMetrics = metrics;
void (async () => {
  const mounted = await render();
  window.__lightingTest = { store, renderer: mounted, scene, generateScene, metrics };
  const root = document.getElementById('app');
  if (root) markInteractive(mounted, root);
})();
