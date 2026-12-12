#!/usr/bin/env node
import { createReadStream, existsSync } from 'node:fs';
import { readFile, stat } from 'node:fs/promises';
import http from 'node:http';
import path from 'node:path';
import process from 'node:process';
import { promisify } from 'node:util';
import { gzip as gzipCallback } from 'node:zlib';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const projectRoot = path.resolve(scriptDir, '..');
const directory = path.resolve(projectRoot, process.argv[2] ?? 'dist');
const port = Number(process.env.PORT ?? process.argv[3] ?? 4173);
const host = process.env.HOST ?? '127.0.0.1';
const gzip = promisify(gzipCallback);
const compressibleExtensions = new Set(['.html', '.js', '.mjs', '.css', '.json', '.svg', '.txt', '.xml', '.webmanifest']);

const MIME = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.mjs', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.svg', 'image/svg+xml'],
  ['.png', 'image/png'],
  ['.jpg', 'image/jpeg'],
  ['.jpeg', 'image/jpeg'],
  ['.webp', 'image/webp'],
  ['.avif', 'image/avif'],
  ['.woff2', 'font/woff2'],
  ['.ico', 'image/x-icon'],
  ['.txt', 'text/plain; charset=utf-8'],
]);

function securityHeaders() {
  return {
    'Content-Security-Policy': "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; font-src 'self'; object-src 'none'; base-uri 'self'; form-action 'self'; frame-ancestors 'none'",
    'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Resource-Policy': 'same-origin',
    'Referrer-Policy': 'no-referrer',
    'X-Content-Type-Options': 'nosniff',
    'X-Frame-Options': 'DENY',
    'Permissions-Policy': 'camera=(), microphone=(), geolocation=()',
  };
}

function safeFileForUrl(urlPath) {
  let decoded;
  try {
    decoded = decodeURIComponent(urlPath);
  } catch {
    return null;
  }
  if (decoded.includes('\0')) return null;
  const relative = decoded === '/' ? 'index.html' : decoded.replace(/^\/+/, '');
  const absolute = path.resolve(directory, relative);
  const relativeToRoot = path.relative(directory, absolute);
  if (relativeToRoot.startsWith('..') || path.isAbsolute(relativeToRoot)) return null;
  return absolute;
}

const server = http.createServer(async (request, response) => {
  try {
    if (!directory.startsWith(`${projectRoot}${path.sep}`)) {
      response.writeHead(404, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Not Found\n');
      return;
    }
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      response.writeHead(405, { ...securityHeaders(), Allow: 'GET, HEAD', 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Method Not Allowed\n');
      return;
    }
    const rawUrl = request.url ?? '/';
    const pathname = new URL(rawUrl, `http://${request.headers.host ?? 'localhost'}`).pathname;
    let file = safeFileForUrl(pathname);
    if (!file) {
      response.writeHead(400, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Bad Request\n');
      return;
    }
    if (existsSync(file) && (await stat(file)).isDirectory()) file = path.join(file, 'index.html');
    if (!existsSync(file) || !(await stat(file)).isFile()) {
      response.writeHead(404, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
      response.end('Not Found\n');
      return;
    }
    const details = await stat(file);
    const extension = path.extname(file).toLowerCase();
    const acceptsGzip = /\bgzip\b/i.test(request.headers['accept-encoding'] ?? '');
    const shouldCompress = request.method === 'GET'
      && acceptsGzip
      && compressibleExtensions.has(extension)
      && details.size >= 1024;
    const headers = {
      ...securityHeaders(),
      'Content-Type': MIME.get(extension) ?? 'application/octet-stream',
      'Content-Length': String(details.size),
      'Last-Modified': details.mtime.toUTCString(),
      Vary: 'Accept-Encoding',
      'Cache-Control': pathname.startsWith('/assets/') || pathname.startsWith('/thumbs/')
        ? 'public, max-age=31536000, immutable'
        : 'no-cache',
    };
    if (shouldCompress) {
      const compressed = await gzip(await readFile(file), { level: 6 });
      headers['Content-Encoding'] = 'gzip';
      headers['Content-Length'] = String(compressed.length);
      response.writeHead(200, headers);
      response.end(compressed);
      return;
    }
    response.writeHead(200, headers);
    if (request.method === 'HEAD') {
      response.end();
      return;
    }
    createReadStream(file).pipe(response);
  } catch (error) {
    response.writeHead(500, { ...securityHeaders(), 'Content-Type': 'text/plain; charset=utf-8' });
    response.end(`Internal Server Error\n${error instanceof Error ? error.message : ''}\n`);
  }
});

server.listen(port, host, () => {
  console.log(`Public archive replay: http://${host}:${port}/`);
  console.log(`Serving read-only directory: ${path.relative(projectRoot, directory) || '.'}`);
});

function shutdown() {
  server.close(() => process.exit(0));
}

process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);
