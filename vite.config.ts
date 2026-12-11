import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { defineConfig } from 'vite';

function readAllowedHosts(): string[] {
  try {
    const raw = JSON.parse(readFileSync(resolve('data/host-allowlist.json'), 'utf8')) as
      | string[]
      | { hosts?: string[] };
    return Array.isArray(raw) ? raw : (raw.hosts ?? []);
  } catch {
    return [];
  }
}

const publicOnly = process.env.PUBLIC_ONLY === '1';

export default defineConfig({
  base: '/',
  plugins: [
    {
      name: 'scorebook-content-security-policy',
      transformIndexHtml(html) {
        const mediaHosts = readAllowedHosts()
          .map((host) => `http://${host} https://${host}`)
          .join(' ');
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
          "manifest-src 'self'",
        ].join('; ');
        return {
          html,
          tags: [
            {
              tag: 'meta',
              attrs: { 'http-equiv': 'Content-Security-Policy', content: csp },
              injectTo: 'head-prepend',
            },
            {
              tag: 'meta',
              attrs: { name: 'referrer', content: 'no-referrer' },
              injectTo: 'head-prepend',
            },
          ],
        };
      },
    },
  ],
  build: {
    target: 'es2022',
    cssCodeSplit: false,
    sourcemap: false,
    modulePreload: false,
    assetsInlineLimit: 0,
    reportCompressedSize: true,
    emptyOutDir: true,
    rollupOptions: {
      input: publicOnly
        ? { index: resolve('share/index.html') }
        : {
            index: resolve('index.html'),
            preview: resolve('preview/index.html'),
            share: resolve('share/index.html'),
          },
      output: {
        entryFileNames: 'assets/[name]-[hash].js',
        chunkFileNames: 'assets/shared-[hash].js',
        assetFileNames: (assetInfo) => {
          if (assetInfo.name?.endsWith('.css')) return 'assets/app-[hash][extname]';
          return 'assets/[name]-[hash][extname]';
        },
      },
    },
  },
  server: {
    host: '127.0.0.1',
    port: 5173,
  },
});
