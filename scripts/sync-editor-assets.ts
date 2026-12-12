import { cpSync, mkdirSync, readFileSync, writeFileSync, existsSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { placeholderSvg } from '../src/shared/illustrations';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const dataset = JSON.parse(readFileSync(join(ROOT, 'data', 'datasets', 'dataset-260.json'), 'utf8'));
const target = join(ROOT, 'dist-editor', 'illustrations');
mkdirSync(target, { recursive: true });
for (const entry of dataset.manifest.illustrations) {
  if (!entry.allowed) continue;
  writeFileSync(join(target, entry.file), placeholderSvg(entry.file, entry.sourceHost));
}
const publicDatasetDir = join(ROOT, 'dist-editor', 'datasets');
mkdirSync(publicDatasetDir, { recursive: true });
if (!existsSync(join(publicDatasetDir, 'dataset-260.json'))) {
  cpSync(join(ROOT, 'data', 'datasets', 'dataset-260.json'), join(publicDatasetDir, 'dataset-260.json'));
}
console.log(`synced ${dataset.manifest.illustrations.filter((e: any) => e.allowed).length} local illustrations to dist-editor`);
