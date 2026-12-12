import { createHash } from 'node:crypto';
import { existsSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join, relative, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const distRoot = resolve(root, 'dist');
const scope = JSON.parse(readFileSync(resolve(root, 'data', 'preview-scope.json'), 'utf8'));

function walkFiles(directory) {
  if (!existsSync(directory)) return [];
  const entries = readdirSyncSafe(directory);
  const files = [];
  for (const entry of entries) {
    const fullPath = join(directory, entry);
    const stats = statSync(fullPath);
    if (stats.isDirectory()) files.push(...walkFiles(fullPath));
    else files.push(fullPath);
  }
  return files;
}

import { readdirSync } from 'node:fs';
function readdirSyncSafe(directory) {
  return readdirSync(directory);
}

const allFiles = walkFiles(distRoot);
const relativeFiles = allFiles.map((file) => relative(distRoot, file).split(sep).join('/'));
const textExtensions = new Set(['.html', '.htm', '.js', '.mjs', '.css', '.json', '.svg', '.txt', '.xml', '.webmanifest', '.map']);
const mapFiles = relativeFiles.filter((file) => file.endsWith('.map'));

const forbiddenMarkers = new Set([
  ...(scope.forbiddenContentMarkers ?? []),
  ...scope.resources
    .filter((resource) => resource.buildMachinePath)
    .map((resource) => resource.buildMachinePath)
]);
for (const resource of scope.resources) {
  if (resource.declaredClassification === 'internal' && resource.address?.startsWith('/')) {
    forbiddenMarkers.add(resource.address);
  }
  if (resource.declaredClassification === 'debug' && resource.address?.startsWith('/')) {
    forbiddenMarkers.add(resource.address);
  }
}
for (const marker of ['/home/zsl/feedback', process.cwd()]) {
  if (marker) forbiddenMarkers.add(marker);
}

const violations = [];
const sourceContentResources = [];
for (const [absolutePath, relativePath] of allFiles.map((file, index) => [file, relativeFiles[index]])) {
  const extension = relativePath.slice(relativePath.lastIndexOf('.')).toLowerCase();
  if (!textExtensions.has(extension)) continue;
  const content = readFileSync(absolutePath, 'utf8');
  if (relativePath.endsWith('.map') || content.includes('sourceMappingURL=') || content.includes('"sourcesContent"')) {
    sourceContentResources.push(relativePath);
  }
  for (const marker of forbiddenMarkers) {
    if (marker && content.includes(marker)) {
      violations.push({ type: 'forbidden-marker', file: relativePath, marker });
    }
  }
}

const publicResourceChecks = [];
for (const resource of scope.resources.filter((item) => item.declaredClassification === 'public')) {
  const publicPath = resource.publicPath ?? '';
  const targetPath = join(distRoot, publicPath);
  const exists = existsSync(targetPath);
  let sha256Match = false;
  let bytes = 0;
  if (exists) {
    const content = readFileSync(targetPath);
    bytes = content.length;
    sha256Match = createHash('sha256').update(content).digest('hex') === resource.sha256;
  }
  publicResourceChecks.push({
    id: resource.id,
    publicPath,
    exists,
    sha256Match,
    bytes,
    expectedBytes: resource.bytes ?? null
  });
  if (!exists || !sha256Match) {
    violations.push({ type: 'public-resource-unavailable-or-hash-mismatch', id: resource.id, publicPath, exists, sha256Match });
  }
}

const internalPathHits = [];
for (const resource of scope.resources.filter((item) => item.declaredClassification !== 'public')) {
  const address = resource.address ?? '';
  const normalizedAddress = address.startsWith('/') ? address.slice(1) : address;
  if (normalizedAddress && relativeFiles.includes(normalizedAddress)) {
    internalPathHits.push({ id: resource.id, address, file: normalizedAddress });
    violations.push({ type: 'internal-resource-present', id: resource.id, address });
  }
}

function referencedInitialAssets(htmlFile) {
  const html = readFileSync(resolve(distRoot, htmlFile), 'utf8');
  const refs = [...html.matchAll(/(?:src|href)="(\.\/assets\/[^"]+\.(?:js|css))"/g)].map((match) => match[1].replace(/^\.\//, ''));
  const unique = [...new Set(refs)];
  return unique.map((file) => {
    const absolute = join(distRoot, file);
    return { file, bytes: existsSync(absolute) ? statSync(absolute).size : 0 };
  });
}

const publicInitialAssets = referencedInitialAssets('index.html');
const adminInitialAssets = referencedInitialAssets('admin.html');
const publicScriptStyleBytes = publicInitialAssets.reduce((sum, asset) => sum + asset.bytes, 0);
const adminScriptStyleBytes = adminInitialAssets.reduce((sum, asset) => sum + asset.bytes, 0);

const totalDistBytes = allFiles.reduce((sum, file) => sum + statSync(file).size, 0);
const report = {
  generatedAt: new Date().toISOString(),
  passed: violations.length === 0 && mapFiles.length === 0 && sourceContentResources.length === 0 && publicResourceChecks.every((item) => item.exists && item.sha256Match),
  dist: {
    fileCount: allFiles.length,
    totalBytes: totalDistBytes,
    totalKiB: Number((totalDistBytes / 1024).toFixed(2))
  },
  checks: {
    debugMapFileCount: mapFiles.length,
    debugMapFiles: mapFiles,
    recoverableSourceContentResourceCount: sourceContentResources.length,
    recoverableSourceContentResources: sourceContentResources,
    forbiddenMarkerViolationCount: violations.filter((item) => item.type === 'forbidden-marker').length,
    internalPathHitCount: internalPathHits.length,
    publicResourceTotal: publicResourceChecks.length,
    publicResourceAvailable: publicResourceChecks.filter((item) => item.exists && item.sha256Match).length,
    publicResourceMisclassificationOrFailure: publicResourceChecks.filter((item) => !item.exists || !item.sha256Match).length,
    publicScriptStyleRawBytes: publicScriptStyleBytes,
    publicScriptStyleRawKiB: Number((publicScriptStyleBytes / 1024).toFixed(2)),
    adminScriptStyleRawBytes: adminScriptStyleBytes,
    adminScriptStyleRawKiB: Number((adminScriptStyleBytes / 1024).toFixed(2))
  },
  publicInitialAssets,
  adminInitialAssets,
  publicResourceChecks,
  internalPathHits,
  violations
};

writeFileSync(resolve(root, 'reports', 'public-artifact-audit.json'), `${JSON.stringify(report, null, 2)}\n`);
console.log(JSON.stringify(report.checks, null, 2));
if (!report.passed) {
  console.error(`Release audit failed with ${violations.length} violations`);
  process.exit(1);
}
console.log('Public artifact audit passed.');
