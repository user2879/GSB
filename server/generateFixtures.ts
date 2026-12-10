import { mkdir, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { makeJpeg } from './jpeg';

export interface FixturePage {
  pageId: string;
  ordinal: number;
  imageId: string;
  width: number;
  height: number;
  bytes: number;
}

export interface FixtureTranscript {
  entryId: string;
  pageId: string;
  text: string;
  empty: boolean;
}

export interface FixtureRevision {
  revision: number;
  pages: FixturePage[];
  transcripts: FixtureTranscript[];
}

export interface FixtureVolume {
  volumeId: string;
  title: string;
  revisions: FixtureRevision[];
}

export interface FixtureSet {
  generatedAt: string;
  volumes: FixtureVolume[];
}

export interface GenerateOptions {
  dataDir: string;
  volumeCount?: number;
  includeFullScale?: boolean;
  pageBytesMin?: number;
  pageBytesMax?: number;
}

const WIDTH = 820;
const HEIGHT = 1140;

function rng(seed: number): () => number {
  let state = (seed >>> 0) || 0x9e3779b9;
  return () => {
    state |= 0;
    state = (state + 0x6d2b79f5) | 0;
    let t = Math.imul(state ^ (state >>> 15), 1 | state);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function pageId(ordinal: number): string {
  return `p${String(ordinal).padStart(4, '0')}`;
}

async function writeImage(
  imageDir: string,
  volumeId: string,
  ordinal: number,
  targetBytes: number,
  random: () => number,
): Promise<FixturePage> {
  const seed = (ordinal * 1_000_003 + Math.floor(random() * 1e9)) >>> 0;
  const { buffer, imageId } = makeJpeg({
    width: WIDTH,
    height: HEIGHT,
    seed,
    targetBytes,
  });
  await writeFile(join(imageDir, `${imageId}.jpg`), buffer);
  return {
    pageId: pageId(ordinal),
    ordinal,
    imageId,
    width: WIDTH,
    height: HEIGHT,
    bytes: buffer.length,
  };
}

function transcriptFor(volumeId: string, pageIdValue: string, index: number, empty: boolean): FixtureTranscript {
  return {
    entryId: `${pageIdValue}-t${index + 1}`,
    pageId: pageIdValue,
    text: empty ? '' : `${volumeId} ${pageIdValue} 段落${index + 1}: بسم الله الرحمن الرحيم`,
    empty,
  };
}

function transcriptsForPages(volumeId: string, pages: FixturePage[], random: () => number): FixtureTranscript[] {
  const entries: FixtureTranscript[] = [];
  for (const page of pages) {
    const count = random() < 0.18 ? 0 : 1 + Math.floor(random() * 3);
    for (let i = 0; i < count; i += 1) {
      const empty = random() < 0.22;
      entries.push(transcriptFor(volumeId, page.pageId, i, empty));
    }
  }
  return entries;
}

function ordinalOf(id: string): number {
  return Number(id.slice(1));
}

function transcriptOnlyRevision(
  volumeId: string,
  previous: FixtureRevision,
  random: () => number,
): FixtureRevision {
  const transcripts = previous.transcripts.map((entry) => ({ ...entry }));
  if (transcripts.length > 0) {
    const index = Math.floor(random() * transcripts.length);
    const target = transcripts[index];
    target.empty = false;
    target.text = `${volumeId} ${target.pageId} 修订段落 r2: الحمد لله رب العالمين`;
  } else {
    const firstPage = previous.pages[0];
    transcripts.push({
      entryId: `${firstPage.pageId}-t1`,
      pageId: firstPage.pageId,
      text: `${volumeId} ${firstPage.pageId} 修订段落 r2: الحمد لله رب العالمين`,
      empty: false,
    });
  }
  return { revision: 2, pages: previous.pages.map((p) => ({ ...p })), transcripts };
}

function pageRemovalRevision(
  volumeId: string,
  previous: FixtureRevision,
  imageDir: string,
  targetBytes: number,
  random: () => number,
): Promise<FixtureRevision> {
  return (async () => {
    const removable = previous.pages.filter((page) => page.ordinal !== 1);
    const removeCount = Math.min(removable.length, 2 + Math.floor(random() * 2));
    const removed = new Set(removable.slice(0, removeCount).map((page) => page.pageId));
    const maxOrdinal = Math.max(...previous.pages.map((page) => page.ordinal));
    const added: FixturePage[] = [];
    for (let i = 0; i < removeCount; i += 1) {
      const ordinal = maxOrdinal + 1 + i;
      added.push(await writeImage(imageDir, volumeId, ordinal, targetBytes, random));
    }
    const pages = [...previous.pages.filter((page) => !removed.has(page.pageId)), ...added];
    const survivingIds = new Set(pages.map((page) => page.pageId));
    const transcripts = previous.transcripts
      .filter((entry) => survivingIds.has(entry.pageId))
      .map((entry) => ({ ...entry }));
    for (const page of added) {
      transcripts.push(transcriptFor(volumeId, page.pageId, 0, false));
    }
    return { revision: 3, pages, transcripts };
  })();
}

export async function generateFixtures(options: GenerateOptions): Promise<FixtureSet> {
  const volumeCount = options.volumeCount ?? 12;
  const minBytes = options.pageBytesMin ?? 120 * 1024;
  const maxBytes = options.pageBytesMax ?? 200 * 1024;
  await rm(options.dataDir, { recursive: true, force: true });
  const imageRoot = join(options.dataDir, 'images');
  await mkdir(imageRoot, { recursive: true });

  const volumes: FixtureVolume[] = [];
  const presets: Array<{ pages: number; label: string }> = [
    { pages: 1, label: '单页残片' },
    { pages: 8, label: '小型卷宗' },
    { pages: 150, label: '长卷宗甲' },
    { pages: 300, label: '长卷宗乙' },
  ];

  for (let v = 0; v < volumeCount; v += 1) {
    const volumeId = `vol-${String(v + 1).padStart(3, '0')}`;
    const preset = presets[v] ?? (options.includeFullScale && v === 4 ? { pages: 300, label: '满规模长卷' } : null);
    const pageCount = preset?.pages ?? 8 + Math.floor(rng(v * 97 + 7)() * 60);
    const random = rng(0x9e3779b9 ^ (v * 2654435761));
    const imageDir = join(imageRoot, volumeId);
    await mkdir(imageDir, { recursive: true });

    const pages: FixturePage[] = [];
    for (let ordinal = 1; ordinal <= pageCount; ordinal += 1) {
      const targetBytes = minBytes + Math.floor(random() * (maxBytes - minBytes));
      pages.push(await writeImage(imageDir, volumeId, ordinal, targetBytes, random));
    }
    const transcripts = transcriptsForPages(volumeId, pages, random);
    const revision1: FixtureRevision = { revision: 1, pages, transcripts };
    const revisions: FixtureRevision[] = [revision1];

    if (pageCount >= 8) {
      revisions.push(transcriptOnlyRevision(volumeId, revision1, random));
      const largeTarget = minBytes + Math.floor(random() * (maxBytes - minBytes));
      revisions.push(
        await pageRemovalRevision(
          volumeId,
          revisions[revisions.length - 1],
          imageDir,
          largeTarget,
          random,
        ),
      );
    }

    volumes.push({
      volumeId,
      title: `中东手稿 ${String(v + 1).padStart(2, '0')} · ${preset?.label ?? '常规卷宗'}`,
      revisions,
    });
  }

  const fixture: FixtureSet = { generatedAt: new Date().toISOString(), volumes };
  await writeFile(join(options.dataDir, 'fixtures.json'), JSON.stringify(fixture));
  return fixture;
}

function parseArgs(): GenerateOptions {
  const args = process.argv.slice(2);
  const get = (flag: string, fallback: string): string => {
    const index = args.indexOf(flag);
    return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
  };
  return {
    dataDir: get('--data-dir', join(process.cwd(), 'data')),
    volumeCount: Number(get('--volumes', '12')),
    includeFullScale: args.includes('--full'),
    pageBytesMin: Number(get('--min-bytes', String(120 * 1024))),
    pageBytesMax: Number(get('--max-bytes', String(200 * 1024))),
  };
}

const invokedPath = process.argv[1]?.replace(/\.js$/, '.ts');
if (invokedPath?.endsWith('generateFixtures.ts')) {
  generateFixtures(parseArgs())
    .then((fixture) => {
      const pages = fixture.volumes.reduce((sum, volume) => sum + volume.revisions[0].pages.length, 0);
      console.log(`生成 ${fixture.volumes.length} 个卷宗、${pages} 个影像页`);
    })
    .catch((error: unknown) => {
      console.error(error);
      process.exit(1);
    });
}

export { ordinalOf };
