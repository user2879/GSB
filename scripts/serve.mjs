import { createReadStream } from 'node:fs';
import { stat } from 'node:fs/promises';
import { createServer } from 'node:http';
import { extname, join, normalize, resolve, sep } from 'node:path';
import { createRegistryState, handleRegistryRequest } from './registry-api.mjs';

const root = resolve(process.cwd(), 'dist');
const port = Number(process.env.PORT ?? 4173);
const host = process.env.HOST ?? '127.0.0.1';
const registryState = createRegistryState();

const mimeTypes = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.svg', 'image/svg+xml'],
  ['.png', 'image/png'],
  ['.jpg', 'image/jpeg'],
  ['.jpeg', 'image/jpeg'],
  ['.webp', 'image/webp'],
  ['.woff2', 'font/woff2'],
  ['.txt', 'text/plain; charset=utf-8'],
]);

function securityHeaders(response) {
  response.setHeader('X-Content-Type-Options', 'nosniff');
  response.setHeader('X-Frame-Options', 'DENY');
  response.setHeader('Referrer-Policy', 'no-referrer');
  response.setHeader('Cross-Origin-Resource-Policy', 'same-origin');
}

function routeToFile(pathname) {
  if (pathname === '/') return 'index.html';
  if (pathname === '/editor' || pathname === '/editor/') return 'editor/index.html';
  if (pathname === '/published' || pathname === '/published/') return 'published/index.html';
  if (pathname === '/registry' || pathname === '/registry/') return 'registry/index.html';
  if (pathname === '/published.html') return 'published.html';
  if (pathname === '/registry.html') return 'registry.html';
  if (pathname.endsWith('/')) return `${pathname.slice(1)}index.html`;
  return pathname.slice(1);
}

async function serveStatic(request, response, pathname) {
  let decoded;
  try {
    decoded = decodeURIComponent(pathname);
  } catch {
    response.statusCode = 400;
    response.end('Bad Request');
    return;
  }
  if (decoded.includes('\0')) {
    response.statusCode = 400;
    response.end('Bad Request');
    return;
  }

  const relative = normalize(routeToFile(decoded)).replace(/^([/\\])+/, '');
  const filePath = resolve(join(root, relative));
  if (filePath !== root && !filePath.startsWith(`${root}${sep}`)) {
    response.statusCode = 404;
    response.end('Not Found');
    return;
  }

  let fileStat;
  try {
    fileStat = await stat(filePath);
  } catch {
    response.statusCode = 404;
    response.end('Not Found');
    return;
  }
  if (!fileStat.isFile()) {
    response.statusCode = 404;
    response.end('Not Found');
    return;
  }

  securityHeaders(response);
  response.setHeader('Content-Type', mimeTypes.get(extname(filePath).toLowerCase()) ?? 'application/octet-stream');
  response.setHeader('Content-Length', fileStat.size);
  response.setHeader(
    'Cache-Control',
    extname(filePath) === '.html' ? 'no-store' : filePath.includes(`${sep}assets${sep}`) ? 'public, max-age=31536000, immutable' : 'public, max-age=300',
  );
  if (request.method === 'HEAD') {
    response.end();
    return;
  }
  createReadStream(filePath).pipe(response);
}

const server = createServer(async (request, response) => {
  try {
    if (await handleRegistryRequest(request, response, registryState)) return;
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      response.statusCode = 405;
      response.setHeader('Allow', 'GET, HEAD');
      response.end('Method Not Allowed');
      return;
    }
    const url = new URL(request.url ?? '/', `http://${request.headers.host ?? '127.0.0.1'}`);
    await serveStatic(request, response, url.pathname);
  } catch (error) {
    response.statusCode = 500;
    response.end(error instanceof Error ? error.message : 'Internal Server Error');
  }
});

server.listen(port, host, () => {
  console.log(`Mural annotation site: http://${host}:${port}/`);
  console.log(`Public result:         http://${host}:${port}/published/`);
  console.log(`Registry page:         http://${host}:${port}/registry/`);
});

for (const signal of ['SIGINT', 'SIGTERM']) {
  process.on(signal, () => server.close(() => process.exit(0)));
}
