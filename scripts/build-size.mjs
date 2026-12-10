import { readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';

const assetsDir = join(process.cwd(), 'dist', 'assets');
const files = readdirSync(assetsDir);
let total = 0;
const rows = [];
for (const file of files) {
  if (!/\.(js|css)$/.test(file)) continue;
  const size = statSync(join(assetsDir, file)).size;
  total += size;
  rows.push({ file, size });
}
for (const row of rows) console.log(`${row.file}: ${(row.size / 1024).toFixed(2)} KiB`);
console.log(`JS+CSS total: ${(total / 1024).toFixed(2)} KiB (gzip 见 vite 输出)`);
console.log(total <= 240 * 1024 ? '档位一: <=240 KiB' : total <= 300 * 1024 ? '档位二: 240~300 KiB' : '超标');
