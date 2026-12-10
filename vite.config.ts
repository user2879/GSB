import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { defineConfig, type Plugin } from 'vite';
// @ts-expect-error 本地 Node ESM 助手没有随包发布声明文件
import { createRegistryState, handleRegistryRequest } from './scripts/registry-api.mjs';

interface HostPolicyFile {
  registry?: {
    endpoint?: string;
  };
}

function loadPolicy(): HostPolicyFile {
  try {
    return JSON.parse(readFileSync(resolve(process.cwd(), 'data/host-allowlist.json'), 'utf8')) as HostPolicyFile;
  } catch {
    return {};
  }
}

function securityPolicy(): Plugin {
  return {
    name: 'annotation-security-policy',
    apply: 'build',
    transformIndexHtml(html, context) {
      const publicPage = context.path?.includes('published') ?? false;
      const policy = [
        "default-src 'self'",
        "script-src 'self'",
        "style-src 'self'",
        "img-src 'self' data:",
        "font-src 'self'",
        publicPage ? "connect-src 'none'" : "connect-src 'self'",
        "object-src 'none'",
        "frame-src 'none'",
        "worker-src 'none'",
        "base-uri 'none'",
        publicPage ? "form-action 'none'" : "form-action 'self'",
      ].join('; ');
      const meta = `<meta http-equiv="Content-Security-Policy" content="${policy}">`;
      return html.replace(/<head\b[^>]*>/i, (head) => `${head}\n    ${meta}`);
    },
  };
}

function registryDevApi(): Plugin {
  const state = createRegistryState();
  return {
    name: 'annotation-registry-dev-api',
    configureServer(server) {
      server.middlewares.use((request, response, next) => {
        void handleRegistryRequest(request, response, state)
          .then((handled: boolean) => {
            if (!handled) next();
          })
          .catch(next);
      });
    },
  };
}

function routeAliases(): Plugin {
  return {
    name: 'annotation-route-aliases',
    configureServer(server) {
      server.middlewares.use((request, _response, next) => {
        const rawUrl = request.url ?? '/';
        const url = new URL(rawUrl, 'http://vite.local');
        const aliases = new Map([
          ['/published', '/published.html'],
          ['/published/', '/published.html'],
          ['/registry', '/registry.html'],
          ['/registry/', '/registry.html'],
          ['/editor', '/index.html'],
          ['/editor/', '/index.html'],
        ]);
        const alias = aliases.get(url.pathname);
        if (alias) request.url = `${alias}${url.search}`;
        next();
      });
    },
  };
}

const policy = loadPolicy();

export default defineConfig({
  base: '/',
  plugins: [routeAliases(), registryDevApi(), securityPolicy()],
  build: {
    target: 'es2022',
    sourcemap: false,
    cssCodeSplit: true,
    modulePreload: false,
    assetsInlineLimit: 0,
    reportCompressedSize: true,
    rollupOptions: {
      input: {
        editor: resolve(process.cwd(), 'index.html'),
        registry: resolve(process.cwd(), 'registry.html'),
        published: resolve(process.cwd(), 'published.html'),
      },
      output: {
        entryFileNames: 'assets/[name]-[hash].js',
        chunkFileNames: 'assets/[name]-[hash].js',
        assetFileNames: 'assets/[name]-[hash][extname]',
      },
    },
  },
  server: {
    host: '127.0.0.1',
    port: 4173,
  },
  define: {
    __REGISTRY_ENDPOINT__: JSON.stringify(policy.registry?.endpoint ?? '/api/registry'),
  },
});
