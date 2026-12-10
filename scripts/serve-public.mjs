#!/usr/bin/env node
// 公开产物只读静态服务：只托管 dist/，并对内部路径/调试映射/sourcemap 做硬拒绝。
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const DIR = path.join(ROOT, 'dist');
const PORT = Number(process.argv[2] || process.env.PORT || 4188);
const HOST = process.env.HOST || '127.0.0.1';

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
  '.woff2': 'font/woff2',
  '.txt': 'text/plain; charset=utf-8',
};

const BLOCKED_PATTERNS = [
  /\.map($|\?)/i,
  /(^|\/)debug[^/]*\.(json|html|js|mjs|ts)$/i,
  /debug-mapping/i,
  /source-directory-index/i,
  /(^|\/)internal(\/|$)/i,
  /(^|\/)import(\/|$)/i,
  /(^|\/)src(\/|$)/i,
  /workspace\.json$/i,
  /trace\.jsonl$/i,
];

function isBlocked(pathname) {
  return BLOCKED_PATTERNS.some((pattern) => pattern.test(pathname));
}

const server = http.createServer((req, res) => {
  if (req.method !== 'GET' && req.method !== 'HEAD') {
    res.writeHead(405, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('method not allowed');
    return;
  }
  let pathname;
  try {
    pathname = decodeURIComponent(new URL(req.url || '/', `http://${HOST}`).pathname);
  } catch {
    res.writeHead(400);
    res.end('bad request');
    return;
  }
  if (pathname.includes('..') || isBlocked(pathname)) {
    res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8', 'X-Content-Type-Options': 'nosniff' });
    res.end('not found');
    return;
  }
  let filePath = path.normalize(path.join(DIR, pathname));
  if (!filePath.startsWith(DIR)) {
    res.writeHead(403);
    res.end('forbidden');
    return;
  }
  if (pathname.endsWith('/')) filePath = path.join(filePath, 'index.html');
  fs.stat(filePath, (statErr, stat) => {
    if (statErr || !stat.isFile()) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('not found');
      return;
    }
    const ext = path.extname(filePath).toLowerCase();
    const cacheControl = ext === '.html' || ext === '.json'
      ? 'no-store'
      : pathname.startsWith('/assets/') || ext === '.svg'
        ? 'public, max-age=3600'
        : 'no-store';
    res.writeHead(200, {
      'Content-Type': MIME[ext] || 'application/octet-stream',
      'X-Content-Type-Options': 'nosniff',
      'Cache-Control': cacheControl,
    });
    if (req.method === 'HEAD') {
      res.end();
      return;
    }
    fs.createReadStream(filePath).pipe(res);
  });
});

server.listen(PORT, HOST, () => {
  const actualPort = server.address()?.port ?? PORT;
  console.log(`public server ready http://${HOST}:${actualPort}/ root=${DIR}`);
});

process.on('SIGTERM', () => server.close(() => process.exit(0)));
process.on('SIGINT', () => server.close(() => process.exit(0)));
