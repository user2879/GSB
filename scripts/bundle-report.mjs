import { readdir, readFile, stat } from 'node:fs/promises';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';

const dist = new URL('../dist/', import.meta.url).pathname;
const rows = [];

async function walk(dir) {
  for (const name of await readdir(dir)) {
    const path = join(dir, name);
    const details = await stat(path);
    if (details.isDirectory()) await walk(path);
    else rows.push({ path, bytes: details.size });
  }
}

await walk(dist);
const appFiles = rows.filter((row) => /\/assets\/.*\.(?:js|css)$/.test(row.path));
const sheetFiles = rows.filter((row) => /\/data\/sheets\/H\d+\/index\.json$/.test(row.path));
const symbolFiles = rows.filter((row) => /\/data\/sheets\/H\d+\/symbols\/.+\.json$/.test(row.path));
let appRaw = 0;
let appGzip = 0;
for (const row of appFiles) {
  appRaw += row.bytes;
  appGzip += gzipSync(await readFile(row.path)).byteLength;
}
const h1 = rows.filter((row) => row.path.includes('/sheets/H001/'));
const h1Raw = h1.reduce((sum, row) => sum + row.bytes, 0);
const report = {
  appRawBytes: appRaw,
  appGzipBytes: appGzip,
  appRawKiB: Math.round((appRaw / 1024) * 100) / 100,
  appGzipKiB: Math.round((appGzip / 1024) * 100) / 100,
  sheetCount: sheetFiles.length,
  symbolResourceCount: symbolFiles.length,
  h001Bytes: h1Raw,
  h001KiB: Math.round((h1Raw / 1024) * 100) / 100,
  generatedFiles: rows.length,
};
console.log(JSON.stringify(report, null, 2));
