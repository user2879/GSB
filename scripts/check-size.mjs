import { readdir, readFile } from 'node:fs/promises';
import { gzipSync } from 'node:zlib';
import { join } from 'node:path';

const assetsDir = join(process.cwd(), 'dist', 'assets');
const files = await readdir(assetsDir);
let raw = 0;
let gz = 0;
for (const file of files) {
  if (!/\.(js|css)$/.test(file)) continue;
  const buffer = await readFile(join(assetsDir, file));
  raw += buffer.length;
  gz += gzipSync(buffer, { level: 9 }).length;
}
const kib = (bytes) => (bytes / 1024).toFixed(1);
console.log(`首屏脚本与样式: 原始 ${kib(raw)} KiB / gzip ${kib(gz)} KiB`);
const tierA = gz <= 340 * 1024;
const tierB = gz <= 460 * 1024;
if (!tierA && !tierB) {
  console.error('体积超出两档上限');
  process.exit(1);
}
console.log(tierA ? '满足档位一（≤340 KiB，TTI ≤2.2s）的体积条件' : '满足档位二（≤460 KiB，TTI ≤1.7s）的体积条件');
