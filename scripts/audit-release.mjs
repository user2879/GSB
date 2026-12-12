#!/usr/bin/env node
import { createHash } from 'node:crypto';
import { existsSync } from 'node:fs';
import { lstat, mkdir, readFile, readdir, stat, writeFile } from 'node:fs/promises';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const projectRoot = path.resolve(scriptDir, '..');
const distArg = process.argv.slice(2).find((arg) => !arg.startsWith('-'));
const distDir = path.resolve(projectRoot, distArg && !distArg.endsWith('.mjs') ? distArg : 'dist');
const writeManifest = process.argv.includes('--write-manifest');
const reportPath = path.join(projectRoot, 'artifacts', 'release-audit.json');
const scopePath = path.join(projectRoot, 'data', 'release-scope.json');
const textExtensions = new Set(['.html', '.css', '.js', '.mjs', '.json', '.svg', '.txt', '.xml', '.webmanifest']);
const forbiddenNames = new Set([
  'volumes.source.json',
  'source-directory-index.json',
  'release-scope.json',
  'digitization-notes.json',
]);

function sha256(bytes) {
  return createHash('sha256').update(bytes).digest('hex');
}

function toPosix(value) {
  return value.split(path.sep).join('/');
}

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
  expression += '$';
  return new RegExp(expression);
}

async function walk(directory) {
  const entries = await readdir(directory, { withFileTypes: true });
  const files = [];
  for (const entry of entries) {
    const absolute = path.join(directory, entry.name);
    if (entry.isSymbolicLink()) {
      files.push({ absolute, relative: toPosix(path.relative(distDir, absolute)), symlink: true });
    } else if (entry.isDirectory()) {
      files.push(...await walk(absolute));
    } else if (entry.isFile()) {
      files.push({ absolute, relative: toPosix(path.relative(distDir, absolute)), symlink: false });
    }
  }
  return files;
}

function resolveReference(reference, fromDirectory = distDir) {
  const cleaned = reference.split('#')[0].split('?')[0];
  if (!cleaned || /^data:/i.test(cleaned) || /^blob:/i.test(cleaned) || /^mailto:/i.test(cleaned)) return null;
  if (/^[a-z][a-z0-9+.-]*:/i.test(cleaned) || cleaned.startsWith('//')) {
    return { external: true, reference: cleaned, file: null };
  }
  const file = cleaned.startsWith('/')
    ? path.resolve(distDir, `.${cleaned}`)
    : path.resolve(fromDirectory, cleaned);
  return { external: false, reference: cleaned, file };
}

function scanForbiddenContent(relative, content, forbidden) {
  const checks = [
    ['source-map-comment', /sourceMappingURL/gi],
    ['source-map-content', /sourcesContent/gi],
    ['build-root', /(?:\/home\/|\/root\/|\/Users\/|[A-Za-z]:\\\\)[^\s"'<>]+/g],
    ['internal-directory', /(?:^|["'(\s])\/?(?:data\/)?internal\//gi],
    ['debug-directory', /(?:^|["'(\s])\/?(?:data\/)?debug\//gi],
    ['internal-canary', /INTERNAL_(?:DIGITIZATION|[A-Z0-9_]{8,})/g],
    ['intranet-host', /10\.42\.0\.17|preview\.internal|intranet\./gi],
    ['source-document', /volumes\.source|source-directory-index|release-scope\.json|digitization-notes/gi],
  ];
  for (const [category, pattern] of checks) {
    pattern.lastIndex = 0;
    if (pattern.test(content)) forbidden.push({ file: relative, category });
  }

  const urlPattern = /https?:\/\/[^\s"'<>)]*/gi;
  for (const match of content.matchAll(urlPattern)) {
    const url = match[0];
    if (url === 'http://www.w3.org/2000/svg') continue;
    forbidden.push({ file: relative, category: 'external-url', value: url.slice(0, 180) });
  }
}

function extractHtmlReferences(relative, content) {
  const references = [];
  const attributePattern = /\b(?:src|href)\s*=\s*(["'])(.*?)\1/gi;
  for (const match of content.matchAll(attributePattern)) {
    const resolved = resolveReference(match[2], path.dirname(path.join(distDir, relative)));
    if (resolved?.external) references.push({ ...resolved, kind: 'html-attribute', source: relative });
    else if (resolved) references.push({ ...resolved, kind: 'html-attribute', source: relative });
  }
  return references;
}

function extractCssReferences(relative, content) {
  const references = [];
  for (const match of content.matchAll(/url\(\s*(["']?)(.*?)\1\s*\)/gi)) {
    const resolved = resolveReference(match[2], path.dirname(path.join(distDir, relative)));
    if (resolved) references.push({ ...resolved, kind: 'css-url', source: relative });
  }
  for (const match of content.matchAll(/@import\s+(["'])(.*?)\1/gi)) {
    const resolved = resolveReference(match[2], path.dirname(path.join(distDir, relative)));
    if (resolved) references.push({ ...resolved, kind: 'css-import', source: relative });
  }
  return references;
}

function walkJson(value, visitor, key = '') {
  if (Array.isArray(value)) {
    for (const item of value) walkJson(item, visitor, key);
    return;
  }
  if (!value || typeof value !== 'object') {
    visitor(key, value);
    return;
  }
  for (const [childKey, childValue] of Object.entries(value)) walkJson(childValue, visitor, childKey);
}

function extractJsonReferences(relative, value) {
  const references = [];
  walkJson(value, (key, child) => {
    if (typeof child !== 'string') return;
    if (!['src', 'file', 'indexFile'].includes(key)) return;
    const resolved = resolveReference(child, distDir);
    if (resolved) references.push({ ...resolved, kind: `json-${key}`, source: relative });
  });
  return references;
}

async function main() {
  if (!existsSync(distDir)) throw new Error(`Publish directory not found: ${path.relative(projectRoot, distDir)}`);
  if (!existsSync(path.join(distDir, 'index.html'))) throw new Error('Publish directory has no index.html.');

  let scope = {};
  try {
    scope = JSON.parse(await readFile(scopePath, 'utf8'));
  } catch {
    scope = {};
  }

  const entries = await walk(distDir);
  const publicPatterns = Array.isArray(scope.publicPatterns) ? scope.publicPatterns.map(globToRegExp) : [];
  const internalPatterns = Array.isArray(scope.internalPatterns) ? scope.internalPatterns.map(globToRegExp) : [];
  const files = [];
  const forbidden = [];
  const references = [];
  const bytesByFile = new Map();
  for (const entry of entries) {
    if (entry.symlink) {
      forbidden.push({ file: entry.relative, category: 'symbolic-link' });
      continue;
    }
    const details = await lstat(entry.absolute);
    const bytes = await readFile(entry.absolute);
    bytesByFile.set(entry.relative, bytes);
    files.push({ path: entry.relative, bytes: details.size, sha256: sha256(bytes) });
    if (entry.relative.endsWith('.map')) forbidden.push({ file: entry.relative, category: 'debug-map-file' });
    if (forbiddenNames.has(path.basename(entry.relative))) {
      forbidden.push({ file: entry.relative, category: 'internal-source-file' });
    }
    if (/^(?:src|scripts|data\/internal|data\/debug|internal|debug)\//.test(entry.relative)) {
      forbidden.push({ file: entry.relative, category: 'internal-directory-file' });
    }
    if (internalPatterns.some((pattern) => pattern.test(entry.relative))) {
      forbidden.push({ file: entry.relative, category: 'scope-internal-match' });
    }
    if (publicPatterns.length > 0 && !publicPatterns.some((pattern) => pattern.test(entry.relative))) {
      forbidden.push({ file: entry.relative, category: 'unscoped-public-file' });
    }
    const extension = path.extname(entry.relative).toLowerCase();
    if (textExtensions.has(extension)) {
      const content = bytes.toString('utf8');
      scanForbiddenContent(entry.relative, content, forbidden);
      if (extension === '.html') references.push(...extractHtmlReferences(entry.relative, content));
      if (extension === '.css') references.push(...extractCssReferences(entry.relative, content));
      if (extension === '.json') {
        try {
          references.push(...extractJsonReferences(entry.relative, JSON.parse(content)));
        } catch (error) {
          forbidden.push({ file: entry.relative, category: `invalid-json:${error.message}` });
        }
      }
    }
  }

  const missingReferences = [];
  const externalReferences = [];
  const checkedReferences = new Set();
  for (const reference of references) {
    const key = `${reference.source}\u0000${reference.reference}`;
    if (checkedReferences.has(key)) continue;
    checkedReferences.add(key);
    if (reference.external) {
      externalReferences.push(reference);
      continue;
    }
    if (!reference.file || !existsSync(reference.file) || !(await stat(reference.file)).isFile()) {
      missingReferences.push(reference);
    }
  }

  const indexHtml = bytesByFile.get('index.html')?.toString('utf8') ?? '';
  const initialScripts = [];
  const initialStyles = [];
  for (const match of indexHtml.matchAll(/<script\b[^>]*\bsrc=["']([^"']+)["'][^>]*>/gi)) {
    const resolved = resolveReference(match[1], distDir);
    if (resolved && !resolved.external) initialScripts.push(resolved.reference);
  }
  for (const match of indexHtml.matchAll(/<link\b[^>]*\brel=["'][^"']*stylesheet[^"']*["'][^>]*\bhref=["']([^"']+)["'][^>]*>/gi)) {
    const resolved = resolveReference(match[1], distDir);
    if (resolved && !resolved.external) initialStyles.push(resolved.reference);
  }
  for (const match of indexHtml.matchAll(/<link\b[^>]*\bhref=["']([^"']+)["'][^>]*\brel=["'][^"']*stylesheet[^"']*["'][^>]*>/gi)) {
    const resolved = resolveReference(match[1], distDir);
    if (resolved && !resolved.external && !initialStyles.includes(resolved.reference)) {
      initialStyles.push(resolved.reference);
    }
  }
  const bundleBytes = [...initialScripts, ...initialStyles].reduce((sum, reference) => {
    const relative = toPosix(path.relative(distDir, resolveReference(reference, distDir).file));
    return sum + (bytesByFile.get(relative)?.length ?? 0);
  }, 0);

  const dataIndexEntry = files.find((file) => file.path === 'data/index.json');
  if (!dataIndexEntry) forbidden.push({ file: 'data/index.json', category: 'missing-catalog-index' });
  const sheetCount = entries.filter((entry) => entry.relative.startsWith('data/sheets/') && entry.relative.endsWith('.json')).length;
  const thumbnailCount = entries.filter((entry) => entry.relative.startsWith('thumbs/')).length;
  if (sheetCount < 1) forbidden.push({ file: 'data/sheets/', category: 'missing-sheet-shards' });
  if (thumbnailCount < 1) forbidden.push({ file: 'thumbs/', category: 'missing-thumbnails' });
  if (bundleBytes > 300 * 1024) forbidden.push({ file: 'index.html', category: 'initial-bundle-over-300KiB' });

  const report = {
    generatedAt: new Date().toISOString(),
    publishDirectory: path.relative(projectRoot, distDir),
    decisionModel: 'explicit-public-manifest',
    releaseScopePresent: Boolean(scope.schemaVersion),
    fileCount: files.length,
    totalBytes: files.reduce((sum, file) => sum + file.bytes, 0),
    initialScripts,
    initialStyles,
    initialScriptAndStyleBytes: bundleBytes,
    initialBundleBudgetBytes: 300 * 1024,
    sheetShardCount: sheetCount,
    thumbnailFileCount: thumbnailCount,
    forbiddenFileCount: new Set(forbidden.filter((item) => item.category.includes('map') || item.category.includes('source') || item.category.includes('internal') || item.category.includes('debug') || item.category.includes('directory')).map((item) => item.file)).size,
    forbiddenHitCount: forbidden.length,
    forbidden,
    externalReferenceCount: externalReferences.length,
    externalReferences,
    missingReferenceCount: missingReferences.length,
    missingReferences,
    debugMapHitCount: forbidden.filter((item) => item.category.includes('map') || item.category.includes('source-map')).length,
    internalPathHitCount: forbidden.filter((item) => ['build-root', 'internal-directory', 'internal-canary', 'intranet-host'].includes(item.category)).length,
    ok: forbidden.length === 0 && missingReferences.length === 0 && externalReferences.length === 0,
  };

  await mkdir(path.dirname(reportPath), { recursive: true });

  if (writeManifest) {
    const publicFiles = files.map((file) => ({
      path: file.path,
      bytes: file.bytes,
      sha256: file.sha256,
      public: true,
    }));
    await writeFile(path.join(distDir, 'release-manifest.json'), `${JSON.stringify({
      schemaVersion: 1,
      policy: 'Only the files listed here are intentionally reachable from the public publish directory.',
      manifestSelf: { path: 'release-manifest.json', public: true, selfDescribed: true },
      publicFiles,
    }, null, 2)}\n`);
  }

  await writeFile(reportPath, `${JSON.stringify(report, null, 2)}\n`);
  if (!report.ok) {
    console.error(`Release audit failed: ${forbidden.length} forbidden hits, ${missingReferences.length} missing references, ${externalReferences.length} external references.`);
    for (const item of forbidden.slice(0, 20)) console.error(`  forbidden ${item.category}: ${item.file}`);
    for (const item of missingReferences.slice(0, 20)) console.error(`  missing: ${item.reference} from ${item.source}`);
    process.exitCode = 1;
    return;
  }
  console.log(
    `Release audit passed: ${files.length} public files, ${sheetCount} sheet shards, ${thumbnailCount} thumbnails, `
    + `${(bundleBytes / 1024).toFixed(1)} KiB initial JS+CSS, 0 forbidden hits and 0 missing references.`,
  );
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
