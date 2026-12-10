import { copyFile, mkdir, readFile, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';

const dist = resolve(process.cwd(), 'dist');
const aliases = [
  ['published.html', 'published/index.html'],
  ['registry.html', 'registry/index.html'],
  ['index.html', 'editor/index.html'],
];

for (const [source, target] of aliases) {
  const targetPath = resolve(dist, target);
  await mkdir(resolve(targetPath, '..'), { recursive: true });
  await copyFile(resolve(dist, source), targetPath);
}

const publishedHtml = await readFile(resolve(dist, 'published.html'), 'utf8');
const publicAssets = new Map();
const queue = [];
for (const match of publishedHtml.matchAll(/(?:src|href)="\/assets\/([^"]+)"/g)) {
  const asset = match[1];
  if (asset && !publicAssets.has(asset)) {
    publicAssets.set(asset, `/published/assets/${asset}`);
    queue.push(asset);
  }
}

while (queue.length > 0) {
  const asset = queue.shift();
  if (!asset) continue;
  const sourcePath = resolve(dist, 'assets', asset);
  const targetPath = resolve(dist, 'published/assets', asset);
  await mkdir(resolve(targetPath, '..'), { recursive: true });
  if (asset.endsWith('.css')) {
    const body = await readFile(sourcePath, 'utf8');
    for (const match of body.matchAll(/url\(\s*["']?\/assets\/([^)"']+)["']?\s*\)/g)) {
      const dependency = match[1];
      if (dependency && !publicAssets.has(dependency)) {
        publicAssets.set(dependency, `/published/assets/${dependency}`);
        queue.push(dependency);
      }
    }
    await writeFile(targetPath, body.replace(/\/assets\/([^)"']+)/g, './$1'), 'utf8');
  } else if (asset.endsWith('.js')) {
    await copyFile(sourcePath, targetPath);
    const body = await readFile(sourcePath, 'utf8');
    for (const match of body.matchAll(/(?:from|import)\s*\(?\s*["']\.\/([^"']+\.js)["']/g)) {
      const dependency = match[1];
      if (dependency && !publicAssets.has(dependency)) {
        publicAssets.set(dependency, `/published/assets/${dependency}`);
        queue.push(dependency);
      }
    }
  } else {
    await copyFile(sourcePath, targetPath);
  }
}

const localizedForFolder = publishedHtml.replace(/\"\/assets\/([^\"]+)\"/g, '"./assets/$1"');
const localizedForRoot = publishedHtml.replace(/\"\/assets\/([^\"]+)\"/g, '"/published/assets/$1"');
await writeFile(resolve(dist, 'published/index.html'), localizedForFolder, 'utf8');
await writeFile(resolve(dist, 'published.html'), localizedForRoot, 'utf8');

console.log(`Created route aliases: ${aliases.map(([, target]) => `/${target.replace(/index\.html$/, '')}`).join(', ')}`);
console.log(`Published assets localized: ${publicAssets.size} files`);
