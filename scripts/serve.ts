import { createServer, type IncomingMessage, type ServerResponse } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { join, normalize, extname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { dirname } from 'node:path';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..', 'dist-public');
const PORT = Number(process.env.PORT ?? 4781);

const MIME: Record<string, string> = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.json': 'application/json; charset=utf-8',
  '.ico': 'image/x-icon',
  '.webp': 'image/webp',
  '.jpg': 'image/jpeg',
  '.woff2': 'font/woff2',
};

function send(res: ServerResponse, status: number, body: string): void {
  res.writeHead(status, {
    'content-type': 'text/plain; charset=utf-8',
    'x-content-type-options': 'nosniff',
    'cache-control': 'no-store',
  });
  res.end(body);
}

const server = createServer(async (req: IncomingMessage, res: ServerResponse) => {
  try {
    const url = new URL(req.url ?? '/', 'http://localhost');
    const pathname = decodeURIComponent(url.pathname);
    if (pathname.includes('..') || pathname.includes('//')) return send(res, 400, 'bad request');
    const ext = extname(pathname).toLowerCase();
    if (ext === '.map' || pathname.includes('.git') || pathname.startsWith('/dist-internal-data')) {
      return send(res, 404, 'not found');
    }
    let rel = normalize(pathname).replace(/^(\.\.[/\\])+/, '');
    if (rel === '/' || rel === '.') rel = '/index.html';
    const file = join(ROOT, rel);
    if (!file.startsWith(ROOT)) return send(res, 403, 'forbidden');
    const info = await stat(file).catch(() => null);
    if (info?.isDirectory()) return send(res, 404, 'directory listing is disabled');
    if (!info || !info.isFile()) {
      const fallback = join(ROOT, `${rel.replace(/\/$/, '')}.html`);
      const fb = await stat(fallback).catch(() => null);
      if (fb?.isFile()) {
        const data = await readFile(fallback);
        res.writeHead(200, { 'content-type': MIME['.html'], 'cache-control': 'no-store' });
        return res.end(data);
      }
      return send(res, 404, 'not found');
    }
    const data = await readFile(file);
    res.writeHead(200, {
      'content-type': MIME[ext] ?? 'application/octet-stream',
      'cache-control': 'no-store',
      'x-content-type-options': 'nosniff',
    });
    res.end(data);
  } catch (err) {
    send(res, 500, `server error: ${(err as Error).message}`);
  }
});

server.listen(PORT, () => {
  console.log(`read-only public server: http://127.0.0.1:${PORT}/ (root=${ROOT})`);
});
