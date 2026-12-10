import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { dirname, extname, join, normalize, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gzipSync } from 'node:zlib';

const root = resolve(join(dirname(fileURLToPath(import.meta.url)), '..', 'dist'));
const port = Number(process.env.PORT ?? 4173);
const mime = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.woff2': 'font/woff2',
  '.png': 'image/png',
};

const requests = [];

createServer(async (request, response) => {
  const url = new URL(request.url ?? '/', `http://127.0.0.1:${port}`);
  if (url.pathname === '/__nursery_stats') {
    response.writeHead(200, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
    response.end(JSON.stringify({ requests, totalBytes: requests.reduce((sum, item) => sum + item.bytes, 0) }));
    return;
  }

  try {
    let pathname = decodeURIComponent(url.pathname);
    if (pathname.endsWith('/')) pathname += 'index.html';
    let filePath = normalize(join(root, pathname));
    if (!filePath.startsWith(root)) {
      response.writeHead(403);
      response.end('forbidden');
      return;
    }
    const info = await stat(filePath).catch(() => null);
    if (!info?.isFile()) {
      const looksLikeAsset = /\.[a-z0-9]+$/i.test(pathname) || pathname.startsWith('/assets/') || pathname.startsWith('/data/') || pathname.startsWith('/fonts/');
      if (looksLikeAsset) {
        requests.push({ at: Date.now(), path: url.pathname, status: 404, bytes: 0, cacheControl: 'no-store' });
        response.writeHead(404, { 'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store' });
        response.end('not found');
        return;
      }
      filePath = join(root, 'index.html');
    }
    const body = await readFile(filePath);
    const extension = extname(filePath);
    const isImmutable = filePath.startsWith(join(root, 'assets')) || filePath.startsWith(join(root, 'fonts'));
    const cacheControl = isImmutable
      ? 'public, max-age=31536000, immutable'
      : extension === '.json'
        ? 'public, max-age=3600'
        : 'no-cache';
    const headers = {
      'content-type': mime[extension] ?? 'application/octet-stream',
      'cache-control': cacheControl,
      etag: `W/"${body.byteLength}-${info?.mtimeMs ?? 0}"`,
      'x-content-type-options': 'nosniff',
    };
    let payload = body;
    if (/\b(?:gzip|br)\b/.test(request.headers['accept-encoding'] ?? '') && /text|json|javascript|svg|font/.test(headers['content-type'])) {
      payload = gzipSync(body, { level: 6 });
      headers['content-encoding'] = 'gzip';
      headers['vary'] = 'accept-encoding';
    }
    headers['content-length'] = String(payload.byteLength);
    requests.push({
      at: Date.now(),
      path: url.pathname,
      status: 200,
      bytes: payload.byteLength,
      cacheControl,
    });
    response.writeHead(200, headers);
    response.end(payload);
  } catch (error) {
    requests.push({ at: Date.now(), path: url.pathname, status: 500, bytes: 0, cacheControl: 'no-store' });
    response.writeHead(500, { 'content-type': 'text/plain; charset=utf-8' });
    response.end(String(error));
  }
}).listen(port, '127.0.0.1', () => {
  console.log(`nursery observation deck: http://127.0.0.1:${port}`);
});
