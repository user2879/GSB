import { createServer } from 'node:http';
import { existsSync, readFileSync, statSync } from 'node:fs';
import { dirname, join, normalize, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const distRoot = resolve(root, 'dist');
const port = Number(process.env.PORT ?? 4173);
const host = process.env.HOST ?? '127.0.0.1';

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.htm': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml; charset=utf-8',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.gif': 'image/gif',
  '.webp': 'image/webp',
  '.ico': 'image/x-icon',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.txt': 'text/plain; charset=utf-8',
  '.map': 'application/json; charset=utf-8'
};

const SECURITY_HEADERS = {
  'Content-Security-Policy':
    "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self'; connect-src 'self'; form-action 'none'; base-uri 'none'; object-src 'none'; frame-ancestors 'none'",
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
  'Permissions-Policy': 'camera=(), microphone=(), geolocation=(), payment=()'
};

function resolvePublicPath(pathname) {
  const decoded = decodeURIComponent(pathname);
  let candidate = normalize(join(distRoot, decoded));
  if (candidate !== distRoot && !candidate.startsWith(distRoot + sep)) {
    return null;
  }
  if (pathname === '/' || pathname.endsWith('/')) {
    candidate = join(candidate, 'index.html');
  } else if (!existsSync(candidate) && !candidate.includes('.')) {
    const withHtml = `${candidate}.html`;
    if (existsSync(withHtml)) candidate = withHtml;
  }
  return candidate;
}

export function createStaticServer() {
  return createServer((request, response) => {
    try {
      const url = new URL(request.url ?? '/', `http://${request.headers.host ?? host}`);
      const filePath = resolvePublicPath(url.pathname);
      if (!filePath || !existsSync(filePath) || !statSync(filePath).isFile()) {
        response.writeHead(404, { ...SECURITY_HEADERS, 'Content-Type': 'text/plain; charset=utf-8' });
        response.end('404 Not Found');
        return;
      }
      const extension = filePath.slice(filePath.lastIndexOf('.')).toLowerCase();
      const content = readFileSync(filePath);
      response.writeHead(200, {
        ...SECURITY_HEADERS,
        'Content-Type': MIME_TYPES[extension] ?? 'application/octet-stream',
        'Content-Length': content.length,
        'Cache-Control': filePath.includes(`${sep}assets${sep}`) ? 'public, max-age=31536000, immutable' : 'no-store'
      });
      response.end(content);
    } catch (error) {
      response.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8' });
      response.end(`500 Internal Server Error: ${error instanceof Error ? error.message : 'unknown'}`);
    }
  });
}

if (process.env.GROTTO_SERVE_LIBRARY !== '1') {
  const server = createStaticServer();
  server.listen(port, host, () => {
    console.log(`Grotto inscription static site listening at http://${host}:${port}/`);
  });
}
