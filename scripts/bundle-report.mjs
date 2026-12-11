import { gzipSync } from 'node:zlib';
import { readdirSync, readFileSync, statSync, writeFileSync, mkdirSync } from 'node:fs';
import { join } from 'node:path';

const assetsDir = join(process.cwd(), 'dist', 'assets');
const rows = [];
let rawTotal = 0;
let gzipTotal = 0;

function walk(dir) {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = join(dir, entry.name);
    if (entry.isDirectory()) {
      walk(full);
    } else if (/\.(js|css)$/.test(entry.name)) {
      const bytes = readFileSync(full);
      const raw = statSync(full).size;
      const gzip = gzipSync(bytes, { level: 9 }).length;
      rawTotal += raw;
      gzipTotal += gzip;
      rows.push({ file: entry.name, rawBytes: raw, gzipBytes: gzip });
    }
  }
}
walk(assetsDir);

const report = {
  rawBytes: rawTotal,
  gzipBytes: gzipTotal,
  rawKiB: +(rawTotal / 1024).toFixed(2),
  gzipKiB: +(gzipTotal / 1024).toFixed(2),
  meets180Combo: gzipTotal <= 180 * 1024,
  meets300Combo: rawTotal <= 300 * 1024,
  files: rows,
};
mkdirSync(join(process.cwd(), 'artifacts'), { recursive: true });
writeFileSync(join(process.cwd(), 'artifacts', 'bundle-report.json'), `${JSON.stringify(report, null, 2)}\n`);
console.table(rows);
console.log(`raw: ${report.rawKiB} KiB | gzip: ${report.gzipKiB} KiB`);
console.log(`≤180 KiB gzip combo: ${report.meets180Combo} | ≤300 KiB raw combo: ${report.meets300Combo}`);
