import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { defineConfig, type Plugin } from 'vite';

interface HostFile {
  imageHosts?: string[];
  linkHosts?: string[];
  sameOriginImagePrefixes?: string[];
}

function loadHosts(): HostFile {
  try {
    return JSON.parse(readFileSync(resolve(process.cwd(), 'public/data/host-allowlist.json'), 'utf8')) as HostFile;
  } catch {
    return {};
  }
}

function cspSource(entry: string): string | null {
  const value = entry.trim().toLowerCase();
  if (!value) return null;
  try {
    const url = new URL(value.includes('://') ? value : `https://${value}`);
    return `${url.protocol}//${url.host}`;
  } catch {
    return null;
  }
}

function contentSecurityPolicy(): Plugin {
  return {
    name: 'duty-board-csp',
    transformIndexHtml(html) {
      const hosts = loadHosts();
      const imageSources = new Set<string>(["'self'"]);
      for (const entry of hosts.imageHosts ?? []) {
        const source = cspSource(entry);
        if (source) {
          imageSources.add(source);
          if (source.startsWith('https://')) imageSources.add(source.replace('https://', 'http://'));
        }
      }
      const policy = [
        "default-src 'self'",
        "script-src 'self'",
        "style-src 'self'",
        `img-src ${[...imageSources].join(' ')}`,
        "font-src 'self'",
        "connect-src 'self'",
        "media-src 'none'",
        "object-src 'none'",
        "frame-src 'none'",
        "worker-src 'none'",
        "base-uri 'none'",
        "form-action 'none'",
      ].join('; ');
      const meta = `<meta http-equiv="Content-Security-Policy" content="${policy}">`;
      return html.replace(/<head\b[^>]*>/i, (head) => `${head}\n    ${meta}`);
    },
  };
}

export default defineConfig({
  base: './',
  plugins: [contentSecurityPolicy()],
  build: {
    target: 'es2022',
    sourcemap: false,
    cssCodeSplit: false,
    modulePreload: false,
    assetsInlineLimit: 0,
    reportCompressedSize: true,
    rollupOptions: {
      output: {
        entryFileNames: 'assets/app-[hash].js',
        chunkFileNames: 'assets/app-[hash].js',
        assetFileNames: (assetInfo) => {
          if (assetInfo.names.some((name) => name.endsWith('.css'))) return 'assets/app-[hash][extname]';
          return 'assets/[name]-[hash][extname]';
        },
      },
    },
  },
});
