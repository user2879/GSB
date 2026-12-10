import { defineConfig } from 'vite';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const here = dirname(fileURLToPath(import.meta.url));

/** 内部联调构建：仅用于本机调试入口，产物输出到 dist-debug，绝不作为公开站点发布。 */
export default defineConfig({
  base: './',
  root: here,
  publicDir: false,
  build: {
    outDir: resolve(here, 'dist-debug'),
    emptyOutDir: true,
    sourcemap: 'inline',
    rollupOptions: {
      input: {
        debug: resolve(here, 'debug.html'),
      },
    },
  },
});
