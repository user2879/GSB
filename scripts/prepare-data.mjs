#!/usr/bin/env node
import { createHash } from 'node:crypto';
import { existsSync } from 'node:fs';
import { copyFile, mkdir, readFile, readdir, rm, stat, writeFile } from 'node:fs/promises';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(scriptDir, '..');
const dataDir = path.join(root, 'data');
const publicDir = path.join(root, 'public');
const generatedPublicDir = path.join(publicDir, 'data');
const generatedThumbDir = path.join(publicDir, 'thumbs');
const generatedSourceDir = path.join(root, 'src', 'generated');
const artifactsDir = path.join(root, 'artifacts');
const scopeFile = path.join(dataDir, 'release-scope.json');

const SOURCE_CANDIDATES = [
  path.join(dataDir, 'volumes.source.json'),
  path.join(dataDir, 'volumes.json'),
  path.join(dataDir, 'volumes.source.jsonl'),
];
const ALLOWED_EXTENSIONS = new Set(['.svg', '.png', '.jpg', '.jpeg', '.webp', '.avif']);
const INTERNAL_PATH_PATTERN = /(?:\/home\/|\/root\/|\/Users\/|[A-Za-z]:\\\\)[^\s，。；、"'<>]+/g;
const INTERNAL_HOST_PATTERN = /https?:\/\/(?:10(?:\.\d{1,3}){3}|127(?:\.\d{1,3}){3}|localhost|192\.168(?:\.\d{1,3}){2}|172\.(?:1[6-9]|2\d|3[01])(?:\.\d{1,3}){2})(?::\d+)?(?:\/[^\s，。；、"'<>]*)?/gi;
const CANARY_PATTERN = /INTERNAL_[A-Z0-9_]{6,}/g;
const fileHashCache = new Map();

function sha256(value) {
  return createHash('sha256').update(value).digest('hex');
}

function pick(object, names, fallback = undefined) {
  for (const name of names) {
    if (object && object[name] !== undefined && object[name] !== null) return object[name];
  }
  return fallback;
}

function normalizeSheetKey(value) {
  return String(value ?? '').normalize('NFKC').replace(/\s+/g, '').toUpperCase();
}

function sanitizePublicText(value) {
  return String(value ?? '')
    .replace(INTERNAL_PATH_PATTERN, '[内部路径已移除]')
    .replace(INTERNAL_HOST_PATTERN, '[内部地址已移除]')
    .replace(CANARY_PATTERN, '[内部标识已移除]');
}

async function readSource() {
  const sourceFile = SOURCE_CANDIDATES.find((candidate) => existsSync(candidate));
  if (!sourceFile) throw new Error('No local volume source file found under data/.');
  const raw = await readFile(sourceFile, 'utf8');
  if (sourceFile.endsWith('.jsonl')) {
    return raw.split(/\r?\n/).filter(Boolean).map((line) => JSON.parse(line));
  }
  const parsed = JSON.parse(raw);
  if (Array.isArray(parsed)) return parsed;
  for (const key of ['volumes', 'records', 'items', 'data']) {
    if (Array.isArray(parsed[key])) return parsed[key];
  }
  throw new Error('The local volume source must be an array or contain a volumes/records/items array.');
}

async function readScope() {
  if (!existsSync(scopeFile)) return {};
  try {
    return JSON.parse(await readFile(scopeFile, 'utf8'));
  } catch (error) {
    throw new Error(`Cannot parse ${path.relative(root, scopeFile)}: ${error.message}`);
  }
}

function isWithin(parent, child) {
  const relative = path.relative(parent, child);
  return relative === '' || (!relative.startsWith('..') && !path.isAbsolute(relative));
}

async function resolveThumbnailSource(sourceValue) {
  const value = String(sourceValue ?? '').trim();
  if (!value) return { state: 'missing-file' };
  if (/^https?:/i.test(value) || /^\/\//.test(value) || /^data:/i.test(value) || /^blob:/i.test(value)) {
    return { state: 'blocked-path' };
  }

  const candidates = [];
  const normalizedValue = value.replace(/\\/g, '/');
  if (path.isAbsolute(value)) {
    candidates.push(path.normalize(value));
  }
  const cleaned = normalizedValue.replace(/^(?:\.?\/)+/, '').replace(/^public\//, '');
  candidates.push(path.resolve(dataDir, cleaned));
  candidates.push(path.resolve(root, cleaned));
  candidates.push(path.resolve(dataDir, 'thumbnails', path.basename(cleaned)));
  candidates.push(path.resolve(publicDir, cleaned));

  const allowedRoots = [root];

  for (const candidate of candidates) {
    if (!existsSync(candidate)) continue;
    let real;
    let details;
    try {
      real = await import('node:fs/promises').then(({ realpath }) => realpath(candidate));
      details = await stat(real);
    } catch {
      continue;
    }
    if (!details.isFile()) continue;
    if (!ALLOWED_EXTENSIONS.has(path.extname(real).toLowerCase())) continue;
    if (!allowedRoots.some((allowedRoot) => isWithin(allowedRoot, real))) continue;
    return { state: 'present', file: real, bytes: details.size };
  }
  return { state: 'missing-file' };
}

function normalizeThumbnailSource(thumb) {
  if (typeof thumb === 'string') return { sourcePath: thumb, title: '' };
  if (!thumb || typeof thumb !== 'object') return { sourcePath: '', title: '' };
  return {
    sourcePath: pick(thumb, ['sourcePath', 'source', 'path', 'file', 'src', 'href', 'url', '原文件', '路径'], ''),
    title: pick(thumb, ['title', 'caption', '题名', '图题'], ''),
  };
}

async function prepareThumbnail(thumb, volumeId, ordinal, copiedFiles) {
  const normalized = normalizeThumbnailSource(thumb);
  const title = sanitizePublicText(normalized.title).trim() || `第${ordinal + 1}幅缩略图`;
  const resolved = await resolveThumbnailSource(normalized.sourcePath);
  const base = {
    id: `${volumeId}-t${String(ordinal + 1).padStart(2, '0')}`,
    ordinal,
    title,
  };
  if (resolved.state !== 'present') {
    return { ...base, src: null, missing: true, sourceState: resolved.state };
  }

  const extension = path.extname(resolved.file).toLowerCase();
  let contentHash = fileHashCache.get(resolved.file);
  if (!contentHash) {
    contentHash = sha256(await readFile(resolved.file));
    fileHashCache.set(resolved.file, contentHash);
  }
  const publicName = `${contentHash.slice(0, 24)}${extension}`;
  const destination = path.join(generatedThumbDir, publicName);
  if (!copiedFiles.has(destination)) {
    await copyFile(resolved.file, destination);
    copiedFiles.add(destination);
  }
  return {
    ...base,
    src: `./thumbs/${publicName}`,
    missing: false,
    bytes: resolved.bytes,
  };
}

function normalizeThumbnailList(value) {
  if (Array.isArray(value)) return value;
  if (value && typeof value === 'object') return Object.values(value);
  return [];
}

async function main() {
  const sourceVolumes = await readSource();
  const scope = await readScope();
  if (!Array.isArray(sourceVolumes) || sourceVolumes.length < 1) throw new Error('The volume source is empty.');

  await rm(generatedPublicDir, { recursive: true, force: true });
  await rm(generatedThumbDir, { recursive: true, force: true });
  await mkdir(path.join(generatedPublicDir, 'sheets'), { recursive: true });
  await mkdir(generatedThumbDir, { recursive: true });
  await mkdir(generatedSourceDir, { recursive: true });
  await mkdir(artifactsDir, { recursive: true });

  const copiedFiles = new Set();
  const volumes = [];
  const sheets = new Map();
  const seenIds = new Set();
  const stats = {
    sourceVolumeCount: sourceVolumes.length,
    emptyDescriptionCount: 0,
    volumesWithMissingThumbnails: 0,
    duplicateThumbnailReferenceCount: 0,
    presentThumbnailCount: 0,
    missingThumbnailCount: 0,
    blockedThumbnailCount: 0,
  };

  for (let sourceIndex = 0; sourceIndex < sourceVolumes.length; sourceIndex += 1) {
    const source = sourceVolumes[sourceIndex];
    if (!source || typeof source !== 'object') throw new Error(`Volume ${sourceIndex + 1} is not an object.`);
    const sheetNumber = String(pick(source, ['sheetNumber', 'mapSheetNumber', 'mapSheet', 'sheet', '图幅编号'], '')).trim();
    const volumeNumber = String(pick(source, ['volumeNumber', 'volumeNo', 'volume', '卷册号'], '')).trim();
    const title = sanitizePublicText(pick(source, ['title', 'name', '题名'], '')).trim();
    const era = sanitizePublicText(pick(source, ['era', 'eraRange', 'yearRange', 'period', '年代区间'], '')).trim();
    const originalDescription = pick(source, ['description', 'summary', '卷册说明'], '');
    const description = sanitizePublicText(originalDescription);
    if (!sheetNumber || !volumeNumber || !title) {
      throw new Error(`Volume ${sourceIndex + 1} is missing its sheet number, volume number, or title.`);
    }
    if (String(originalDescription).length > 600) {
      throw new Error(`Volume ${sourceIndex + 1} description exceeds 600 characters.`);
    }

    const id = `v-${sha256(`${sheetNumber}\u0000${volumeNumber}\u0000${title}\u0000${sourceIndex}`).slice(0, 24)}`;
    if (seenIds.has(id)) throw new Error(`Duplicate derived volume id: ${id}`);
    seenIds.add(id);

    const thumbnailSources = normalizeThumbnailList(pick(source, ['thumbnails', 'images', '缩略图'], []));
    if (thumbnailSources.length > 4) throw new Error(`Volume ${sourceIndex + 1} has more than four thumbnails.`);
    const thumbnails = [];
    const seenSourceRefs = new Map();
    for (let ordinal = 0; ordinal < thumbnailSources.length; ordinal += 1) {
      const thumb = await prepareThumbnail(thumbnailSources[ordinal], id, ordinal, copiedFiles);
      thumbnails.push(thumb);
      if (thumb.missing) {
        stats.missingThumbnailCount += 1;
        if (thumb.sourceState === 'blocked-path') stats.blockedThumbnailCount += 1;
      } else {
        stats.presentThumbnailCount += 1;
      }
      const normalizedSource = normalizeThumbnailSource(thumbnailSources[ordinal]).sourcePath;
      if (normalizedSource && seenSourceRefs.has(normalizedSource)) {
        stats.duplicateThumbnailReferenceCount += 1;
      } else if (normalizedSource) {
        seenSourceRefs.set(normalizedSource, true);
      }
    }
    const descriptionMissing = description.trim().length === 0;
    if (descriptionMissing) stats.emptyDescriptionCount += 1;
    if (thumbnails.some((thumb) => thumb.missing)) stats.volumesWithMissingThumbnails += 1;

    const volume = {
      id,
      sheetNumber,
      volumeNumber,
      title,
      era,
      description,
      descriptionMissing,
      thumbnails,
    };
    volumes.push(volume);

    const sheetKey = normalizeSheetKey(sheetNumber);
    if (!sheets.has(sheetKey)) {
      sheets.set(sheetKey, {
        sheetNumber,
        key: sheetKey,
        file: `./data/sheets/sheet-${sha256(sheetKey).slice(0, 20)}.json`,
        volumes: [],
      });
    }
    sheets.get(sheetKey).volumes.push(volume);
  }

  const sheetEntries = [...sheets.values()].sort((left, right) => left.sheetNumber.localeCompare(right.sheetNumber, 'zh-CN'));
  for (const sheet of sheetEntries) {
    await writeFile(
      path.join(generatedPublicDir, 'sheets', path.basename(sheet.file)),
      `${JSON.stringify({ sheetNumber: sheet.sheetNumber, volumes: sheet.volumes })}\n`,
    );
  }

  const index = {
    schemaVersion: 1,
    title: String(scope.delivery ?? 'district-land-archive-atlas'),
    volumeCount: volumes.length,
    sheetCount: sheetEntries.length,
    sheets: sheetEntries.map((sheet) => ({
      sheetNumber: sheet.sheetNumber,
      key: sheet.key,
      file: sheet.file,
      volumeCount: sheet.volumes.length,
    })),
    order: volumes.map((volume) => ({ id: volume.id, sheetNumber: volume.sheetNumber })),
  };
  await writeFile(path.join(generatedPublicDir, 'index.json'), `${JSON.stringify(index)}\n`);

  const usedSheets = new Set();
  const initialVolumes = [];
  for (const volume of volumes) {
    const sheetKey = normalizeSheetKey(volume.sheetNumber);
    if (usedSheets.has(sheetKey)) continue;
    if (volume.descriptionMissing || !volume.thumbnails.some((thumb) => !thumb.missing)) continue;
    initialVolumes.push(volume);
    usedSheets.add(sheetKey);
    if (initialVolumes.length === 8) break;
  }
  if (initialVolumes.length < 8) {
    for (const volume of volumes) {
      if (initialVolumes.includes(volume)) continue;
      initialVolumes.push(volume);
      if (initialVolumes.length === 8) break;
    }
  }

  await writeFile(
    path.join(generatedSourceDir, 'bootstrap.json'),
    `${JSON.stringify({ initialVolumes, indexFile: './data/index.json' })}\n`,
  );

  const report = {
    generatedAt: new Date().toISOString(),
    sourceVolumeCount: stats.sourceVolumeCount,
    publicVolumeCount: volumes.length,
    sheetCount: sheetEntries.length,
    initialVolumeCount: initialVolumes.length,
    emptyDescriptionCount: stats.emptyDescriptionCount,
    volumesWithMissingThumbnails: stats.volumesWithMissingThumbnails,
    duplicateThumbnailReferenceCount: stats.duplicateThumbnailReferenceCount,
    presentThumbnailCount: stats.presentThumbnailCount,
    missingThumbnailCount: stats.missingThumbnailCount,
    blockedThumbnailCount: stats.blockedThumbnailCount,
    copiedThumbnailFileCount: copiedFiles.size,
    publicThumbnailByteCount: (await Promise.all(
      [...copiedFiles].map(async (file) => (await stat(file)).size),
    )).reduce((sum, bytes) => sum + bytes, 0),
    sourceFilesExcluded: [
      'data/volumes.source.json',
      'data/release-scope.json',
      'data/internal/**',
      'data/debug/**',
      'data/source-directory-index.json',
    ],
  };
  await writeFile(path.join(artifactsDir, 'data-preparation.json'), `${JSON.stringify(report, null, 2)}\n`);

  console.log(
    `Prepared ${volumes.length} volumes across ${sheetEntries.length} sheets; `
    + `${stats.presentThumbnailCount} images published, ${stats.missingThumbnailCount} missing hints preserved.`,
  );
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
