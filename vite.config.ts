import { defineConfig } from 'vite';
import { resolve } from 'node:path';

export default defineConfig({
  base: './',
  build: {
    target: 'es2020',
    sourcemap: false,
    cssCodeSplit: false,
    reportCompressedSize: true,
    rollupOptions: {
      input: {
        edit: resolve(__dirname, 'index.html'),
        view: resolve(__dirname, 'view.html')
      }
    }
  },
  server: {
    port: 4173,
    strictPort: true
  }
});
