import { copyFile, mkdir, readFile, stat, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { generateCorpusToDisk } from './generate-corpus.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const PUBLIC_DATA = path.join(ROOT, 'public', 'data');

async function exists(file) {
  try {
    await stat(file);
    return true;
  } catch {
    return false;
  }
}

async function resolveCorpusFile() {
  const candidates = [
    process.env.WORK_CONDITIONS_FILE,
    path.join(ROOT, 'input', 'work-conditions.json'),
    path.join(ROOT, 'data', 'work-conditions.source.json'),
  ].filter(Boolean);
  for (const candidate of candidates) {
    if (await exists(candidate)) return candidate;
  }
  await generateCorpusToDisk();
  return path.join(ROOT, 'data', 'work-conditions.source.json');
}

async function resolveHostFile() {
  const candidates = [
    process.env.HOST_ALLOWLIST_FILE,
    path.join(ROOT, 'input', 'host-allowlist.json'),
    path.join(ROOT, 'data', 'host-allowlist.json'),
  ].filter(Boolean);
  for (const candidate of candidates) {
    if (await exists(candidate)) return candidate;
  }
  throw new Error('缺少 host allowlist：data/host-allowlist.json');
}

function entriesFrom(root) {
  if (Array.isArray(root)) return root;
  if (!root || typeof root !== 'object') return [];
  for (const key of ['entries', 'items', 'conditions', 'records', 'corpus', 'data']) {
    const candidate = root[key];
    if (Array.isArray(candidate)) return candidate;
    if (candidate && typeof candidate === 'object') {
      for (const nestedKey of ['entries', 'items', 'conditions']) {
        if (Array.isArray(candidate[nestedKey])) return candidate[nestedKey];
      }
    }
  }
  return [];
}

function publicCorpus(root, entries) {
  const schemaVersion = root && typeof root === 'object' && typeof root.schemaVersion === 'number'
    ? root.schemaVersion
    : 1;
  return {
    schemaVersion,
    count: entries.length,
    entries,
  };
}

async function main() {
  await mkdir(PUBLIC_DATA, { recursive: true });
  const corpusFile = await resolveCorpusFile();
  const hostFile = await resolveHostFile();
  const rawCorpus = JSON.parse(await readFile(corpusFile, 'utf8'));
  const entries = entriesFrom(rawCorpus);
  if (entries.length === 0) throw new Error(`语料中没有条目：${corpusFile}`);
  if (entries.length > 2000) throw new Error(`语料条目数异常：${entries.length}`);
  const outputCorpus = publicCorpus(rawCorpus, entries);
  const corpusText = JSON.stringify(outputCorpus);
  await writeFile(path.join(PUBLIC_DATA, 'work-conditions.json'), corpusText, 'utf8');
  await copyFile(hostFile, path.join(PUBLIC_DATA, 'host-allowlist.json'));

  const sizes = entries.map((entry) => Buffer.byteLength(String(entry?.template ?? entry?.content ?? entry?.body ?? ''), 'utf8'));
  const summary = {
    count: entries.length,
    corpusSource: path.relative(ROOT, corpusFile).replaceAll(path.sep, '/'),
    hostSource: path.relative(ROOT, hostFile).replaceAll(path.sep, '/'),
    publicCorpusBytes: Buffer.byteLength(corpusText, 'utf8'),
    minEntryBytes: Math.min(...sizes),
    maxEntryBytes: Math.max(...sizes),
    totalEntryBytes: sizes.reduce((sum, value) => sum + value, 0),
  };
  await mkdir(path.join(ROOT, 'reports'), { recursive: true });
  await writeFile(path.join(ROOT, 'reports', 'corpus-summary.json'), `${JSON.stringify(summary, null, 2)}\n`, 'utf8');
  console.log(`Prepared ${summary.count} entries (${summary.publicCorpusBytes} bytes) for public build.`);
}

main().catch((error) => {
  console.error(error instanceof Error ? error.stack ?? error.message : error);
  process.exitCode = 1;
});
