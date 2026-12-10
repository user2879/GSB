import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const IMPORT = path.join(ROOT, 'import');
const PUBLIC = path.join(ROOT, 'public');

function copyDirClean(from, to) {
  fs.rmSync(to, { recursive: true, force: true });
  fs.mkdirSync(to, { recursive: true });
  for (const entry of fs.readdirSync(from, { withFileTypes: true })) {
    const src = path.join(from, entry.name);
    const dst = path.join(to, entry.name);
    if (entry.isDirectory()) copyDirClean(src, dst);
    else fs.copyFileSync(src, dst);
  }
}

function copyFileIfExists(from, to) {
  if (!fs.existsSync(from)) {
    throw new Error(`missing generated input: ${from}（先运行 npm run gen:corpus）`);
  }
  fs.mkdirSync(path.dirname(to), { recursive: true });
  fs.copyFileSync(from, to);
}

copyDirClean(path.join(IMPORT, 'manuscripts'), path.join(PUBLIC, 'data', 'manuscripts'));
copyDirClean(path.join(IMPORT, 'glyphs'), path.join(PUBLIC, 'glyphs'));
copyFileIfExists(path.join(IMPORT, 'manifest.json'), path.join(PUBLIC, 'data', 'manifest.json'));
copyFileIfExists(path.join(IMPORT, 'resource-whitelist.json'), path.join(PUBLIC, 'data', 'resource-whitelist.json'));

const manuscriptCount = fs.readdirSync(path.join(PUBLIC, 'data', 'manuscripts')).length;
const glyphCount = fs.readdirSync(path.join(PUBLIC, 'glyphs')).length;
console.log(`sync: ${manuscriptCount} manuscripts, ${glyphCount} glyphs -> public/`);
