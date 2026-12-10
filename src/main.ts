import './styles.css';
import { NurseryApp } from './app';
import { indexNursery, loadNurseryData } from './data';

function loadingMarkup(): string {
  return `
    <div class="boot-screen">
      <div class="boot-mark" aria-hidden="true">
        <svg viewBox="0 0 64 64"><path d="M12 40c8-15 20-20 31-16 7 2 11 7 13 13-9 9-23 12-36 6l-8-3Z"/><path d="m12 40-8-11c2 7 2 14 0 21l8-10Z"/><circle cx="43" cy="34" r="3"/></svg>
      </div>
      <p class="boot-title">育苗观察台</p>
      <p class="boot-copy">正在装载本地育苗资料与阶段图样</p>
      <span class="spinner" aria-hidden="true"></span>
    </div>`;
}

function errorMarkup(error: unknown): string {
  const message = error instanceof Error ? error.message : String(error);
  return `
    <div class="boot-screen boot-error" role="alert">
      <p class="boot-title">观察台未能装载</p>
      <p class="boot-copy">${message.replace(/[<>&]/g, (character) => ({ '<': '&lt;', '>': '&gt;', '&': '&amp;' }[character] ?? character))}</p>
      <button type="button" onclick="location.reload()">重新装载</button>
    </div>`;
}

async function boot(): Promise<void> {
  const root = document.getElementById('app');
  if (!root) throw new Error('#app 不存在');
  root.innerHTML = loadingMarkup();

  try {
    const data = await loadNurseryData();
    const index = indexNursery(data);
    const app = new NurseryApp(root, data, index);

    await app.setInitialView();
    await app.prepareAssets();
    await Promise.race([document.fonts.ready, new Promise((resolve) => setTimeout(resolve, 1500))]);
    app.refreshCurrentView();
    await app.markFirstReady();

    const api: NonNullable<Window['__nurseryApp']> = {
      data,
      index,
      app,
      assets: app.assets,
      metrics: app.metrics,
      switchView: (periodId: string, zoneId: string) => app.setView(periodId, zoneId, 'api'),
      getViewState: () => app.getViewState(),
      getWater: (pondId: string, periodId: string) => index.samples.get(`${pondId}\u0000${periodId}`),
      assetSnapshot: () => app.assets.snapshot(),
    };
    window.__nurseryApp = api;
    window.__nurseryTest = api;
  } catch (error) {
    root.innerHTML = errorMarkup(error);
    root.dataset.ready = 'error';
    root.dataset.viewReady = 'error';
    root.setAttribute('aria-busy', 'false');
  }
}

void boot();
