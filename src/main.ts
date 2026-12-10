import './styles.css';
import { ApiClient } from './core/api';
import { Store } from './core/store';
import { App } from './ui/app';

async function bootstrap(): Promise<void> {
  const api = new ApiClient({ base: '/api' });
  const store = new Store(api);

  const root = document.getElementById('app');
  if (!root) throw new Error('缺少 #app 挂载点');

  const metas = await api.listVolumes();
  if (metas.length === 0) {
    root.textContent = '资料接口没有可用卷宗';
    return;
  }

  const requestedId = new URL(window.location.href).searchParams.get('volume');
  const initial = metas.some((meta) => meta.volumeId === requestedId)
    ? requestedId!
    : metas[0].volumeId;
  const app = new App(store, api);
  root.append(app.element);
  await app.start(metas, initial);

  let reconcileInFlight = false;
  const triggerReconcile = async (): Promise<void> => {
    if (reconcileInFlight || document.visibilityState !== 'visible') return;
    reconcileInFlight = true;
    try {
      await app.reconcile();
    } finally {
      reconcileInFlight = false;
    }
  };

  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible') void triggerReconcile();
  });
  window.addEventListener('pageshow', () => {
    void triggerReconcile();
  });
  document.addEventListener('resume', () => {
    void triggerReconcile();
  });

  const activeId = store.getActiveVolumeId();
  if (activeId) {
    api.subscribe(activeId, () => {
      void triggerReconcile();
    });
  }

  (window as unknown as { __appState: unknown }).__appState = {
    getView: (volumeId?: string) => store.getView(volumeId),
    getActiveVolumeId: () => store.getActiveVolumeId(),
  };
}

void bootstrap();
