import { createReadStream, existsSync, readFileSync, statSync } from 'node:fs';
import { createServer } from 'node:http';
import { extname, join, normalize, resolve, sep } from 'node:path';
import { createGzip } from 'node:zlib';

const root = resolve(process.env.DIST_DIR ?? (process.env.PUBLIC_ONLY === '1' ? 'dist-public' : 'dist'));
const port = Number(process.env.PORT ?? 4173);
const host = process.env.HOST ?? '127.0.0.1';

function allowedHosts() {
  try {
    const parsed = JSON.parse(readFileSync('data/host-allowlist.json', 'utf8'));
    return Array.isArray(parsed) ? parsed : (parsed.hosts ?? []);
  } catch {
    return [];
  }
}

const mediaHosts = allowedHosts().map((item) => `http://${item} https://${item}`).join(' ');
const csp = [
  "default-src 'self'",
  "script-src 'self'",
  "style-src 'self' 'unsafe-inline'",
  `img-src 'self' data: blob: ${mediaHosts}`.trim(),
  `media-src 'self' data: blob: ${mediaHosts}`.trim(),
  "connect-src 'self'",
  "font-src 'self' data:",
  "object-src 'none'",
  "frame-src 'none'",
  "form-action 'none'",
  "base-uri 'self'",
].join('; ');

const mimeTypes = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.mjs', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.svg', 'image/svg+xml; charset=utf-8'],
  ['.wav', 'audio/wav'],
  ['.mp3', 'audio/mpeg'],
  ['.png', 'image/png'],
  ['.jpg', 'image/jpeg'],
  ['.jpeg', 'image/jpeg'],
  ['.webp', 'image/webp'],
  ['.ico', 'image/x-icon'],
  ['.woff2', 'font/woff2'],
  ['.txt', 'text/plain; charset=utf-8'],
]);

function securityHeaders(extra = {}) {
  return {
    'Content-Security-Policy': csp,
    'X-Content-Type-Options': 'nosniff',
    'X-Frame-Options': 'DENY',
    'Referrer-Policy': 'no-referrer',
    'Permissions-Policy': 'camera=(), microphone=(), geolocation=()',
    ...extra,
  };
}

function resolveFile(pathname) {
  const decoded = decodeURIComponent(pathname);
  const clean = normalize(decoded).replace(/^([/\\])+/, '');
  const candidate = resolve(join(root, clean));
  if (candidate !== root && !candidate.startsWith(`${root}${sep}`)) return null;
  const candidates = [];
  if (statSafe(candidate)?.isDirectory() || pathname.endsWith('/')) candidates.push(join(candidate, 'index.html'));
  else {
    candidates.push(candidate);
    if (!extname(candidate)) {
      candidates.push(join(candidate, 'index.html'));
      candidates.push(`${candidate}.html`);
    }
  }
  return candidates.find((item) => statSafe(item)?.isFile()) ?? null;
}

function statSafe(path) {
  try {
    return statSync(path);
  } catch {
    return null;
  }
}

function parseRange(header, size) {
  if (!header) return null;
  const match = /^bytes=(\d*)-(\d*)$/.exec(header.trim());
  if (!match) return null;
  let start = match[1] ? Number(match[1]) : 0;
  let end = match[2] ? Number(match[2]) : size - 1;
  if (!match[1] && match[2]) {
    start = Math.max(0, size - Number(match[2]));
    end = size - 1;
  }
  if (!Number.isFinite(start) || !Number.isFinite(end) || start < 0 || end < start || start >= size) return null;
  return { start, end: Math.min(end, size - 1) };
}

const server = createServer((request, response) => {
  if (request.method !== 'GET' && request.method !== 'HEAD') {
    response.writeHead(405, securityHeaders({ Allow: 'GET, HEAD' }));
    response.end('Method Not Allowed');
    return;
  }

  let pathname;
  try {
    pathname = new URL(request.url ?? '/', `http://${host}:${port}`).pathname;
  } catch {
    response.writeHead(400, securityHeaders());
    response.end('Bad Request');
    return;
  }

  const file = resolveFile(pathname);
  if (!file) {
    response.writeHead(404, securityHeaders({ 'Content-Type': 'text/plain; charset=utf-8' }));
    response.end('Not Found');
    return;
  }

  const stat = statSafe(file);
  if (!stat) {
    response.writeHead(404, securityHeaders());
    response.end('Not Found');
    return;
  }

  const extension = extname(file).toLowerCase();
  const type = mimeTypes.get(extension) ?? 'application/octet-stream';
  const compressible = /^(?:text\/|application\/(?:json|javascript)|image\/svg)/.test(type);
  const shouldGzip = compressible && /\bgzip\b/.test(request.headers['accept-encoding'] ?? '');
  const range = parseRange(request.headers.range, stat.size);
  const cacheControl = file.includes(`${sep}assets${sep}`)
    ? 'public, max-age=31536000, immutable'
    : extension === '.json'
      ? 'no-store'
      : 'no-cache';
  const headers = securityHeaders({
    'Content-Type': type,
    'Cache-Control': cacheControl,
    'Accept-Ranges': 'bytes',
  });

  if (range) {
    headers['Content-Range'] = `bytes ${range.start}-${range.end}/${stat.size}`;
    headers['Content-Length'] = String(range.end - range.start + 1);
    response.writeHead(206, headers);
    if (request.method === 'HEAD') response.end();
    else createReadStream(file, { start: range.start, end: range.end }).pipe(response);
    return;
  }

  if (shouldGzip) {
    headers['Content-Encoding'] = 'gzip';
    headers['Vary'] = 'Accept-Encoding';
    response.writeHead(200, headers);
    if (request.method === 'HEAD') response.end();
    else createReadStream(file).pipe(createGzip({ level: 6 })).pipe(response);
    return;
  }

  headers['Content-Length'] = String(stat.size);
  response.writeHead(200, headers);
  if (request.method === 'HEAD') response.end();
  else createReadStream(file).pipe(response);
});

server.listen(port, host, () => {
  process.stdout.write(`serving ${root} at http://${host}:${port}/\n`);
});

for (const signal of ['SIGINT', 'SIGTERM']) {
  process.on(signal, () => server.close(() => process.exit(0)));
}
