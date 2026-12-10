import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import path from 'node:path';
import { gzipSync } from 'node:zlib';
import { fileURLToPath, pathToFileURL } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const DIST = path.join(ROOT, 'dist');
const compressionCache = new Map();

const MIME_TYPES = {
  '.css': 'text/css; charset=utf-8',
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml; charset=utf-8',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.ico': 'image/x-icon',
  '.txt': 'text/plain; charset=utf-8',
};

function isCompressible(file) {
  return /\.(?:css|html|js|json|svg|txt)$/i.test(file);
}

async function compressed(buffer, file) {
  if (!isCompressible(file)) return null;
  const cached = compressionCache.get(file);
  if (cached) return cached;
  const value = gzipSync(buffer, { level: 9 });
  compressionCache.set(file, value);
  return value;
}

function securityHeaders() {
  return {
    'Cache-Control': 'no-store',
    'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Resource-Policy': 'same-origin',
    'Referrer-Policy': 'no-referrer',
    'X-Content-Type-Options': 'nosniff',
    'X-Frame-Options': 'DENY',
  };
}

function resolveRequestPath(url) {
  const parsed = new URL(url, 'http://localhost');
  let pathname = decodeURIComponent(parsed.pathname);
  if (pathname.endsWith('/')) pathname += 'index.html';
  const normalized = path.posix.normalize(pathname).replace(/^\/+/, '');
  if (!normalized || normalized.startsWith('..') || normalized.includes('/../')) return null;
  return path.join(DIST, normalized);
}

export async function startStaticServer({ port = 4173, host = '127.0.0.1' } = {}) {
  const server = createServer(async (request, response) => {
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      response.writeHead(405, { ...securityHeaders(), Allow: 'GET, HEAD', 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Method Not Allowed');
      return;
    }
    const file = resolveRequestPath(request.url ?? '/');
    if (!file) {
      response.writeHead(400, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Bad Request');
      return;
    }
    try {
      const info = await stat(file);
      if (!info.isFile()) throw new Error('not a file');
      const content = await readFile(file);
      const acceptEncoding = String(request.headers['accept-encoding'] ?? '');
      const useGzip = /\bgzip\b/i.test(acceptEncoding) && isCompressible(file);
      const body = useGzip ? await compressed(content, file) : content;
      const headers = {
        ...securityHeaders(),
        'Content-Type': MIME_TYPES[path.extname(file).toLowerCase()] ?? 'application/octet-stream',
        'Content-Length': String(body?.byteLength ?? content.byteLength),
      };
      if (useGzip && body) headers['Content-Encoding'] = 'gzip';
      response.writeHead(200, headers);
      if (request.method === 'HEAD') response.end();
      else response.end(body ?? content);
    } catch {
      response.writeHead(404, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Not Found');
    }
  });
  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, host, resolve);
  });
  return server;
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  const port = Number(process.env.PORT ?? 4173);
  const host = process.env.HOST ?? '127.0.0.1';
  const server = await startStaticServer({ port, host });
  console.log(`Serving dist/ read-only at http://${host}:${port}/`);
  const shutdown = () => server.close(() => process.exit(0));
  process.once('SIGINT', shutdown);
  process.once('SIGTERM', shutdown);
}
