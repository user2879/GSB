// 导入目录中旧站点的公开构建配置快照（故障状态，仅作整改证据保留）。
// 问题：公开构建把内部调试入口 debug.html 与内部调试数据目录一并作为输入/拷贝，
// 导致 dist 中出现 /internal-debug/... 引用与内部主机地址。
import { defineConfig } from 'vite';
import { resolve } from 'node:path';

export default defineConfig({
  build: {
    outDir: 'dist',
    sourcemap: true,
    rollupOptions: {
      input: {
        main: resolve(__dirname, '../../index.html'),
        // 错误：内部调试入口被纳入“公开”构建输入
        debug: resolve(__dirname, '../../debug.html'),
      },
    },
  },
  // 错误：把内部调试材料目录整体拷进公开产物
  publicDir: resolve(__dirname, '../internal-debug-assets'),
});
