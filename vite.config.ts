import { defineConfig } from 'vite';

export default defineConfig({
  publicDir: 'catalog',
  build: {
    target: 'es2020',
    cssCodeSplit: false,
    sourcemap: false,
    reportCompressedSize: true,
    assetsInlineLimit: 4096,
    rollupOptions: {
      output: {
        entryFileNames: 'assets/atlas-[hash].js',
        chunkFileNames: 'assets/chunk-[hash].js',
        assetFileNames: 'assets/atlas-[hash][extname]',
      },
    },
  },
});
