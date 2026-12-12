#!/usr/bin/env node
import { existsSync } from 'node:fs';
import { mkdir, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(scriptDir, '..');
const distDir = path.resolve(root, process.argv[2] ?? 'dist');
const scopePath = path.join(root, 'data', 'release-scope.json');
const reportPath = path.join(root, 'artifacts', 'release-prune.json');

function globToRegExp(pattern) {
  const normalized = String(pattern).replace(/^\/+/, '').replace(/^dist\//, '');
  let expression = '^';
  for (let index = 0; index < normalized.length; index += 1) {
    const character = normalized[index];
    if (character === '*' && normalized[index + 1] === '*') {
      if (normalized[index + 2] === '/') {
        expression += '(?:.*/)?';
        index += 2;
      } else {
        expression += '.*';
        index += 1;
      }
    } else if (character === '*') {
      expression += '[^/]*';
    } else if (character === '?') {
      expression += '[^/]';
    } else {
      expression += character.replace(/[.+^${}()|[\]\\]/g, '\\$&');
    }
  }
  return new RegExp(`${expression}$`);
}

async function walk(directory) {
  const files = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const absolute = path.join(directory, entry.name);
    if (entry.isDirectory()) files.push(...await walk(absolute));
    else if (entry.isFile() || entry.isSymbolicLink()) files.push(absolute);
  }
  return files;
}

async function main() {
  if (!existsSync(scopePath)) throw new Error('Release scope is required before pruning.');
  const scope = JSON.parse(await readFile(scopePath, 'utf8'));
  const publicPatterns = (scope.publicPatterns ?? []).map(globToRegExp);
  const internalPatterns = (scope.internalPatterns ?? []).map(globToRegExp);
  const removed = [];
  const kept = [];

  for (const absolute of await walk(distDir)) {
    const relative = path.relative(distDir, absolute).split(path.sep).join('/');
    const publicMatch = publicPatterns.length === 0 || publicPatterns.some((pattern) => pattern.test(relative));
    const internalMatch = internalPatterns.some((pattern) => pattern.test(relative)) || relative.endsWith('.map');
    if (!publicMatch || internalMatch) {
      await rm(absolute, { force: true });
      removed.push({ path: relative, reason: internalMatch ? 'internal-or-debug' : 'outside-public-scope' });
    } else {
      kept.push(relative);
    }
  }

  if (!kept.includes('index.html')) throw new Error('Release pruning removed index.html; check publicPatterns.');
  await mkdir(path.dirname(reportPath), { recursive: true });
  await writeFile(reportPath, `${JSON.stringify({
    generatedAt: new Date().toISOString(),
    keptFileCount: kept.length,
    removedFileCount: removed.length,
    removed,
  }, null, 2)}\n`);
  console.log(`Release scope pruning: ${kept.length} public files kept, ${removed.length} files withheld.`);
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
