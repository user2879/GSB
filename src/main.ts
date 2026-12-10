import './styles.css';
import { AtlasApp, markInteractive } from './app';
import type { CacheManifest, CatalogDocument } from './types';

async function json<T>(path: string): Promise<T> {
  const response = await fetch(new URL(path, document.baseURI), { cache: 'force-cache' });
  if (!response.ok) throw new Error(`资料读取失败：${path} (${response.status})`);
  return response.json() as Promise<T>;
}

async function boot(): Promise<void> {
  const root = document.querySelector<HTMLElement>('#app');
  if (!root) throw new Error('缺少图鉴根节点');
  try {
    const [catalog, manifest] = await Promise.all([
      json<CatalogDocument>('species.json'),
      json<CacheManifest>('cache-manifest.json'),
    ]);
    const app = new AtlasApp(root, catalog, manifest);
    markInteractive(root, app);
    (window as unknown as { __atlas: AtlasApp }).__atlas = app;
  } catch (error) {
    root.dataset.ready = 'error';
    root.setAttribute('aria-busy', 'false');
    const subtitle = root.querySelector('#catalog-subtitle');
    if (subtitle) subtitle.textContent = '离线资料装载失败，请检查本地资料与缓存清单。';
    console.error(error);
  }
}

void boot();
