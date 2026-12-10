import { createReadStream, existsSync, statSync } from 'node:fs';
import { extname, join, normalize } from 'node:path';
import { createServer } from 'node:http';

const root = join(process.cwd(), 'dist');
const port = Number(process.env.PORT ?? 4173);
const host = process.env.HOST ?? '127.0.0.1';
const types = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.jpg', 'image/jpeg'],
  ['.jpeg', 'image/jpeg'],
  ['.webp', 'image/webp'],
  ['.svg', 'image/svg+xml'],
  ['.woff2', 'font/woff2'],
]);

const server = createServer((request, response) => {
  let pathname;
  try {
    pathname = decodeURIComponent(new URL(request.url ?? '/', `http://${request.headers.host ?? '127.0.0.1'}`).pathname);
  } catch {
    response.writeHead(400, { 'content-type': 'text/plain; charset=utf-8' });
    response.end('Bad request');
    return;
  }
  if (pathname.endsWith('/')) pathname += 'index.html';
  const target = normalize(join(root, pathname));
  if (!target.startsWith(root) || !existsSync(target) || !statSync(target).isFile()) {
    const fallback = join(root, 'index.html');
    if (request.headers.accept?.includes('text/html') && existsSync(fallback)) {
      response.writeHead(200, { 'content-type': types.get('.html'), 'cache-control': 'no-cache' });
      createReadStream(fallback).pipe(response);
    } else {
      response.writeHead(404, { 'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store' });
      response.end('Not found');
    }
    return;
  }
  const ext = extname(target).toLowerCase();
  const immutable = target.includes(`${join(root, 'assets')}`) || target.includes(`${join(root, 'images')}`);
  response.writeHead(200, {
    'content-type': types.get(ext) ?? 'application/octet-stream',
    'content-length': statSync(target).size,
    'cache-control': immutable ? 'public, max-age=31536000, immutable' : 'no-cache',
  });
  createReadStream(target).pipe(response);
});

server.listen(port, host, () => console.log(`图鉴静态服务：http://${host}:${port}/`));
