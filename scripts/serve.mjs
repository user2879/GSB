import { createReadStream } from 'node:fs';
import { stat } from 'node:fs/promises';
import { createServer } from 'node:http';
import { extname, join, normalize, resolve, sep } from 'node:path';
import { gzipSync } from 'node:zlib';

const ROOT = resolve(new URL('../dist/', import.meta.url).pathname);
const argv = process.argv.slice(2);

function argument(name, fallback) {
  const index = argv.indexOf(`--${name}`);
  if (index >= 0 && argv[index + 1]) return argv[index + 1];
  const inline = argv.find((value) => value.startsWith(`--${name}=`));
  return inline ? inline.slice(name.length + 3) : fallback;
}

const host = argument('host', process.env.HOST ?? '127.0.0.1');
const port = Number(argument('port', process.env.PORT ?? 4173));

const MIME = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.mjs', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.svg', 'image/svg+xml; charset=utf-8'],
  ['.png', 'image/png'],
  ['.webp', 'image/webp'],
  ['.woff2', 'font/woff2'],
  ['.txt', 'text/plain; charset=utf-8'],
]);

const gzipCache = new Map();

function headersFor(path, size) {
  const extension = extname(path).toLowerCase();
  const headers = {
    'Content-Type': MIME.get(extension) ?? 'application/octet-stream',
    'Content-Length': String(size),
    'Timing-Allow-Origin': '*',
    'X-Content-Type-Options': 'nosniff',
    'Referrer-Policy': 'same-origin',
    'Cross-Origin-Resource-Policy': 'same-origin',
    'Cache-Control': path.endsWith('index.html')
      ? 'no-cache'
      : path.includes(`${sep}assets${sep}`)
        ? 'public, max-age=31536000, immutable'
        : 'public, max-age=86400',
    Vary: 'Accept-Encoding',
  };
  return headers;
}

async function resolveFile(pathname) {
  let decoded;
  try {
    decoded = decodeURIComponent(pathname);
  } catch {
    return null;
  }
  const relative = normalize(decoded).replace(/^(\.\.(?:\/|\\|$))+/, '').replace(/^[/\\]+/, '');
  let candidate = resolve(join(ROOT, relative));
  if (!candidate.startsWith(ROOT + sep) && candidate !== ROOT) return null;

  try {
    const details = await stat(candidate);
    if (details.isDirectory()) candidate = join(candidate, 'index.html');
    if ((await stat(candidate)).isFile()) return candidate;
  } catch {
    /* try SPA fallback below */
  }

  const isData = decoded.startsWith('/data/') || decoded.startsWith('data/');
  const hasExtension = extname(decoded) !== '';
  if (!isData && !hasExtension) {
    candidate = join(ROOT, 'index.html');
    try {
      if ((await stat(candidate)).isFile()) return candidate;
    } catch {
      return null;
    }
  }
  return null;
}

async function sendFile(request, response, path, status = 200) {
  const body = await import('node:fs/promises').then(({ readFile }) => readFile(path));
  const details = await stat(path);
  const extension = extname(path).toLowerCase();
  const compressible = ['.html', '.js', '.mjs', '.css', '.json', '.svg', '.txt'].includes(extension);
  const acceptsGzip = String(request.headers['accept-encoding'] ?? '').includes('gzip');
  let payload = body;
  const headers = headersFor(path, body.byteLength);
  if (compressible && acceptsGzip) {
    const cacheKey = `${path}:${details.mtimeMs}:${body.byteLength}`;
    let compressed = gzipCache.get(cacheKey);
    if (!compressed) {
      compressed = gzipSync(body, { level: 9 });
      gzipCache.set(cacheKey, compressed);
    }
    payload = compressed;
    headers['Content-Encoding'] = 'gzip';
    headers['Content-Length'] = String(compressed.byteLength);
  }
  response.writeHead(status, headers);
  if (request.method === 'HEAD') response.end();
  else response.end(payload);
}

const server = createServer(async (request, response) => {
  if (request.method !== 'GET' && request.method !== 'HEAD') {
    response.writeHead(405, { Allow: 'GET, HEAD', 'Content-Type': 'text/plain; charset=utf-8' });
    response.end('read-only static service');
    return;
  }
  try {
    const url = new URL(request.url ?? '/', `http://${request.headers.host ?? 'localhost'}`);
    const file = await resolveFile(url.pathname);
    if (!file) {
      response.writeHead(404, {
        'Content-Type': 'text/plain; charset=utf-8',
        'Cache-Control': 'no-store',
        'X-Content-Type-Options': 'nosniff',
      });
      response.end('not found');
      return;
    }
    await sendFile(request, response, file);
  } catch (error) {
    response.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8', 'Cache-Control': 'no-store' });
    response.end(`server error: ${error instanceof Error ? error.message : String(error)}`);
  }
});

server.listen(port, host, () => {
  console.log(`read-only tactile map service: http://${host}:${port}/`);
});
