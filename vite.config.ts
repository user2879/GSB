import { defineConfig } from 'vite';
import { resolve } from 'node:path';

export default defineConfig({
  build: {
    outDir: 'dist-editor',
    sourcemap: false,
    cssCodeSplit: false,
    rollupOptions: {
      input: {
        editor: resolve(__dirname, 'editor.html'),
      },
      output: {
        manualChunks: undefined,
      },
    },
  },
  server: { port: 5173 },
});
