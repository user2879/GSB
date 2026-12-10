import { createServer, type IncomingMessage, type ServerResponse } from 'node:http';
import { createReadStream, existsSync } from 'node:fs';
import { readFile } from 'node:fs/promises';
import { stat } from 'node:fs/promises';
import { join, normalize, extname } from 'node:path';
import type {
  FixturePage,
  FixtureRevision,
  FixtureTranscript,
  FixtureVolume,
  FixtureSet,
} from './generateFixtures';

export interface ServerHandle {
  port: number;
  close: () => Promise<void>;
  publishRevision: (volumeId: string, kind: 'transcripts' | 'pages') => Promise<number>;
}

interface LiveState {
  volumes: Map<string, FixtureVolume>;
  imageDir: string;
  listeners: Map<string, Set<(revision: number) => void>>;
}

type PageDelta =
  | { kind: 'upsert'; page: FixturePage }
  | { kind: 'remove'; pageId: string };

type TranscriptDelta =
  | { kind: 'upsert'; entry: FixtureTranscript }
  | { kind: 'remove'; entryId: string };

function sendJson(response: ServerResponse, status: number, body: unknown): void {
  const payload = JSON.stringify(body);
  response.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store',
  });
  response.end(payload);
}

function currentRevision(volume: FixtureVolume): number {
  return volume.revisions[volume.revisions.length - 1].revision;
}

function buildDelta(
  volume: FixtureVolume,
  fromRevision: number,
): { toRevision: number; pages: PageDelta[]; transcripts: TranscriptDelta[] } | null {
  const baseIndex = volume.revisions.findIndex((item) => item.revision === fromRevision);
  if (baseIndex < 0) return null;
  const base = volume.revisions[baseIndex];
  const head = volume.revisions[volume.revisions.length - 1];
  const basePages = new Map(base.pages.map((page) => [page.pageId, page]));
  const headPages = new Map(head.pages.map((page) => [page.pageId, page]));
  const pageDeltas: PageDelta[] = [];
  for (const [pageId, page] of headPages) {
    const old = basePages.get(pageId);
    if (!old || JSON.stringify(old) !== JSON.stringify(page)) {
      pageDeltas.push({ kind: 'upsert', page });
    }
  }
  for (const pageId of basePages.keys()) {
    if (!headPages.has(pageId)) pageDeltas.push({ kind: 'remove', pageId });
  }
  const baseEntries = new Map(base.transcripts.map((entry) => [entry.entryId, entry]));
  const headEntries = new Map(head.transcripts.map((entry) => [entry.entryId, entry]));
  const transcriptDeltas: TranscriptDelta[] = [];
  for (const [entryId, entry] of headEntries) {
    const old = baseEntries.get(entryId);
    if (!old || JSON.stringify(old) !== JSON.stringify(entry)) {
      transcriptDeltas.push({ kind: 'upsert', entry });
    }
  }
  for (const entryId of baseEntries.keys()) {
    if (!headEntries.has(entryId)) transcriptDeltas.push({ kind: 'remove', entryId });
  }
  return { toRevision: head.revision, pages: pageDeltas, transcripts: transcriptDeltas };
}

export async function startServer(options: {
  dataDir: string;
  distDir?: string;
  port?: number;
}): Promise<ServerHandle> {
  const fixture = JSON.parse(
    await readFile(join(options.dataDir, 'fixtures.json'), 'utf8'),
  ) as FixtureSet;
  const state: LiveState = {
    volumes: new Map(fixture.volumes.map((volume) => [volume.volumeId, volume])),
    imageDir: join(options.dataDir, 'images'),
    listeners: new Map(),
  };

  const mime = new Map([
    ['.html', 'text/html; charset=utf-8'],
    ['.js', 'text/javascript; charset=utf-8'],
    ['.css', 'text/css; charset=utf-8'],
    ['.json', 'application/json; charset=utf-8'],
    ['.jpg', 'image/jpeg'],
    ['.svg', 'image/svg+xml'],
    ['.png', 'image/png'],
    ['.woff2', 'font/woff2'],
  ]);

  async function serveStatic(response: ServerResponse, urlPath: string, distDir: string): Promise<void> {
    const clean = normalize(urlPath).replace(/^(\.\.[/\\])+/, '');
    let filePath = join(distDir, clean === '/' ? 'index.html' : clean);
    if (!existsSync(filePath) || !extname(filePath)) filePath = join(distDir, 'index.html');
    try {
      const info = await stat(filePath);
      const ext = extname(filePath);
      response.writeHead(200, {
        'Content-Type': mime.get(ext) ?? 'application/octet-stream',
        'Content-Length': info.size,
        'Cache-Control': ext === '.html' ? 'no-cache' : 'public, max-age=31536000, immutable',
      });
      createReadStream(filePath).pipe(response);
    } catch {
      response.writeHead(404);
      response.end('not found');
    }
  }

  const server = createServer((request, response) => {
    void handle(request, response);
  });

  async function handle(request: IncomingMessage, response: ServerResponse): Promise<void> {
    const url = new URL(request.url ?? '/', 'http://localhost');
    const { pathname } = url;

    const benchPublish = pathname.match(/^\/api\/bench\/volumes\/([^/]+)\/publish$/);
    if (benchPublish && request.method === 'POST') {
      const volumeId = decodeURIComponent(benchPublish[1]);
      const chunks: Buffer[] = [];
      for await (const chunk of request) chunks.push(chunk as Buffer);
      const body = JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}') as {
        kind?: 'transcripts' | 'pages';
      };
      const revision = await publishRevision(volumeId, body.kind ?? 'transcripts');
      sendJson(response, 200, { revision });
      return;
    }

    if (pathname === '/api/volumes' && request.method === 'GET') {
      const metas = [...state.volumes.values()].map((volume) => ({
        volumeId: volume.volumeId,
        title: volume.title,
        revision: currentRevision(volume),
        pageCount: volume.revisions[volume.revisions.length - 1].pages.length,
      }));
      sendJson(response, 200, metas);
      return;
    }

    const volumeMatch = pathname.match(/^\/api\/volumes\/([^/]+)(\/([^/]+))?(\/([^/]+))?$/);
    if (volumeMatch) {
      const volumeId = decodeURIComponent(volumeMatch[1]);
      const segment2 = volumeMatch[3];
      const segment3 = volumeMatch[5];
      const volume = state.volumes.get(volumeId);
      if (!volume) {
        sendJson(response, 404, { error: '卷宗不存在' });
        return;
      }

      if (!segment2 && request.method === 'GET') {
        const head = volume.revisions[volume.revisions.length - 1];
        const etag = `"r${head.revision}"`;
        if (request.headers['if-none-match'] === etag) {
          response.writeHead(304, { ETag: etag, 'Cache-Control': 'no-store' });
          response.end();
          return;
        }
        response.writeHead(200, {
          'Content-Type': 'application/json; charset=utf-8',
          ETag: etag,
          'Cache-Control': 'no-store',
        });
        response.end(
          JSON.stringify({
            volumeId,
            revision: head.revision,
            pages: head.pages,
            transcripts: head.transcripts,
          }),
        );
        return;
      }

      if (segment2 === 'delta' && request.method === 'GET') {
        const from = Number(url.searchParams.get('from') ?? '0');
        if (from === currentRevision(volume)) {
          response.writeHead(304, { 'Cache-Control': 'no-store' });
          response.end();
          return;
        }
        const delta = buildDelta(volume, from);
        if (!delta) {
          sendJson(response, 409, { error: '增量基线不可用，请重新拉取快照' });
          return;
        }
        sendJson(response, 200, { volumeId, fromRevision: from, ...delta });
        return;
      }

      if (segment2 === 'images' && segment3 && request.method === 'GET') {
        const rawId = decodeURIComponent(segment3);
        const imageId = rawId.endsWith('.jpg') ? rawId.slice(0, -4) : rawId;
        const filePath = join(state.imageDir, volumeId, `${imageId}.jpg`);
        if (!existsSync(filePath)) {
          sendJson(response, 404, { error: '影像不存在' });
          return;
        }
        const info = await stat(filePath);
        const immu = `"${imageId}"`;
        if (request.headers['if-none-match'] === immu) {
          response.writeHead(304, { ETag: immu });
          response.end();
          return;
        }
        response.writeHead(200, {
          'Content-Type': 'image/jpeg',
          'Content-Length': info.size,
          ETag: immu,
          'Cache-Control': 'public, max-age=31536000, immutable',
        });
        createReadStream(filePath).pipe(response);
        return;
      }

      if (segment2 === 'transcripts' && request.method === 'POST') {
        const chunks: Buffer[] = [];
        for await (const chunk of request) chunks.push(chunk as Buffer);
        const body = JSON.parse(Buffer.concat(chunks).toString('utf8')) as {
          revision: number;
          pageId: string;
          entryId: string;
          text: string;
        };
        const head = volume.revisions[volume.revisions.length - 1];
        if (body.revision !== head.revision) {
          sendJson(response, 409, { error: '修订已过期', revision: head.revision });
          return;
        }
        if (!head.pages.some((page) => page.pageId === body.pageId)) {
          sendJson(response, 410, { error: '影像页已删除' });
          return;
        }
        const next: FixtureRevision = {
          revision: head.revision + 1,
          pages: head.pages.map((page) => ({ ...page })),
          transcripts: head.transcripts.map((entry) =>
            entry.entryId === body.entryId
              ? { ...entry, text: body.text, empty: body.text.trim().length === 0 }
              : { ...entry },
          ),
        };
        if (!next.transcripts.some((entry) => entry.entryId === body.entryId)) {
          next.transcripts.push({
            entryId: body.entryId,
            pageId: body.pageId,
            text: body.text,
            empty: body.text.trim().length === 0,
          });
        }
        volume.revisions.push(next);
        notify(volumeId, next.revision);
        sendJson(response, 200, { revision: next.revision, entryId: body.entryId });
        return;
      }

      if (segment2 === 'events' && request.method === 'GET') {
        response.writeHead(200, {
          'Content-Type': 'text/event-stream',
          'Cache-Control': 'no-store',
          Connection: 'keep-alive',
        });
        response.write(`event: revision\ndata: ${JSON.stringify({ revision: currentRevision(volume) })}\n\n`);
        const listener = (revision: number) => {
          response.write(`event: revision\ndata: ${JSON.stringify({ revision })}\n\n`);
        };
        const set = state.listeners.get(volumeId) ?? new Set<(revision: number) => void>();
        set.add(listener);
        state.listeners.set(volumeId, set);
        request.on('close', () => set.delete(listener));
        return;
      }
    }

    if (options.distDir) {
      await serveStatic(response, pathname, options.distDir);
      return;
    }
    sendJson(response, 404, { error: '未知路径' });
  }

  function notify(volumeId: string, revision: number): void {
    const set = state.listeners.get(volumeId);
    if (!set) return;
    for (const listener of set) listener(revision);
  }

  async function publishRevision(volumeId: string, kind: 'transcripts' | 'pages'): Promise<number> {
    const volume = state.volumes.get(volumeId);
    if (!volume) throw new Error('卷宗不存在');
    const head = volume.revisions[volume.revisions.length - 1];
    const revision = head.revision + 1;
    if (kind === 'transcripts') {
      const target = head.transcripts.find((entry) => !entry.empty) ?? head.transcripts[0];
      const transcripts = head.transcripts.map((entry) =>
        entry.entryId === target?.entryId
          ? { ...entry, empty: false, text: `服务器发布修订 r${revision}: نص جديد` }
          : { ...entry },
      );
      volume.revisions.push({ revision, pages: head.pages.map((page) => ({ ...page })), transcripts });
    } else {
      const removable = head.pages.filter((page) => page.ordinal !== 1);
      const victim = removable[0] ?? head.pages[0];
      const maxOrdinal = Math.max(...head.pages.map((page) => page.ordinal));
      const ordinal = maxOrdinal + 1;
      const { buffer, imageId } = await makePublishedImage(volumeId, ordinal);
      const { writeFile } = await import('node:fs/promises');
      await writeFile(join(state.imageDir, volumeId, `${imageId}.jpg`), buffer);
      const newPage: FixturePage = {
        pageId: `p${String(ordinal).padStart(4, '0')}`,
        ordinal,
        imageId,
        width: 820,
        height: 1140,
        bytes: buffer.length,
      };
      const pages = [...head.pages.filter((page) => page.pageId !== victim.pageId), newPage];
      const transcripts = head.transcripts
        .filter((entry) => entry.pageId !== victim.pageId)
        .map((entry) => ({ ...entry }));
      transcripts.push({
        entryId: `${newPage.pageId}-t1`,
        pageId: newPage.pageId,
        text: `新增页 ${newPage.pageId} 转写`,
        empty: false,
      });
      volume.revisions.push({ revision, pages, transcripts });
    }
    notify(volumeId, revision);
    return revision;
  }

  await new Promise<void>((resolve) => {
    server.listen(options.port ?? 5179, () => resolve());
  });
  const address = server.address();
  const port = typeof address === 'object' && address ? address.port : options.port ?? 5179;
  return {
    port,
    publishRevision,
    close: () =>
      new Promise<void>((resolve, reject) => server.close((error) => (error ? reject(error) : resolve()))),
  };
}

async function makePublishedImage(
  volumeId: string,
  ordinal: number,
): Promise<{ buffer: Buffer; imageId: string }> {
  const { makeJpeg } = await import('./jpeg');
  return makeJpeg({
    width: 820,
    height: 1140,
    seed: (Number(volumeId.replace(/\D/g, '')) * 7919 + ordinal) >>> 0,
    targetBytes: 140 * 1024,
  });
}

if (process.argv[1]?.replace(/\.js$/, '.ts').endsWith('server.ts')) {
  const distDir = existsSync(join(process.cwd(), 'dist')) ? join(process.cwd(), 'dist') : undefined;
  startServer({
    dataDir: join(process.cwd(), 'data'),
    distDir,
    port: Number(process.env.PORT ?? 5179),
  })
    .then((handle) => {
      console.log(`资料接口与构建产物已托管: http://localhost:${handle.port}`);
    })
    .catch((error: unknown) => {
      console.error(error);
      process.exit(1);
    });
}
