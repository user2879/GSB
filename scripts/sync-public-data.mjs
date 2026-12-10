// 将 import/ 下的权威语料与白名单同步到 public/data，Vite 构建时原样拷入 dist/data。
import { copyFileSync, mkdirSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const outDir = resolve(root, 'public/data');
mkdirSync(outDir, { recursive: true });
for (const file of ['comments.corpus.json', 'icon-whitelist.json']) {
  copyFileSync(resolve(root, 'import', file), resolve(outDir, file));
  console.log(`synced import/${file} -> public/data/${file}`);
}
