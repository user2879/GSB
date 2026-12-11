// 离线缓存：首次访问后，应用外壳与本地静态数据全部由 Cache Storage 提供，
// 断网后刷新与查询仍可完成。
const CACHE = 'dike-patrol-console-v3';

self.addEventListener('install', (event) => {
  event.waitUntil(
    caches.open(CACHE).then((cache) =>
      cache.addAll([
        new URL('index.html', self.registration.scope),
        new URL('', self.registration.scope),
      ]),
    ),
  );
  self.skipWaiting();
});

self.addEventListener('activate', (event) => {
  event.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys.filter((key) => key !== CACHE).map((key) => caches.delete(key))))
      .then(() => self.clients.claim()),
  );
});

function cacheKey(request) {
  const url = new URL(request.url);
  url.search = '';
  return url.toString();
}

self.addEventListener('fetch', (event) => {
  if (event.request.method !== 'GET') return;
  const url = new URL(event.request.url);
  if (url.origin !== self.location.origin) return;
  event.respondWith(
    caches.open(CACHE).then(async (cache) => {
      const key = cacheKey(event.request);
      const cached = await cache.match(key);
      if (cached) return cached;
      try {
        const res = await fetch(event.request);
        if (res.ok) cache.put(key, res.clone());
        return res;
      } catch {
        if (event.request.mode === 'navigate') {
          const shell = await cache.match(new URL('index.html', self.registration.scope).toString());
          if (shell) return shell;
        }
        return new Response('offline', { status: 503, statusText: 'Offline' });
      }
    }),
  );
});
