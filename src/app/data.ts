import type { AnnotationComment, IconWhitelist } from '../core/types.js';

export interface CorpusBundle {
  comments: AnnotationComment[];
  whitelistHosts: string[];
  whitelist: IconWhitelist;
  corpusMeta: { count: number; batchWindowSize: number; schema: string };
}

async function fetchJson<T>(url: string): Promise<T> {
  const response = await fetch(url, { cache: 'no-store' });
  if (!response.ok) {
    throw new Error(`无法加载本地数据 ${url}: HTTP ${response.status}`);
  }
  return (await response.json()) as T;
}

/** 公开产物运行时从 dist/data 读取语料与白名单（由 import/ 目录经同步脚本复制）。 */
export async function loadBundle(): Promise<CorpusBundle> {
  const [corpus, whitelist] = await Promise.all([
    fetchJson<{
      schema: string;
      count: number;
      batchWindowSize: number;
      comments: AnnotationComment[];
    }>('data/comments.corpus.json'),
    fetchJson<IconWhitelist>('data/icon-whitelist.json'),
  ]);
  if (!Array.isArray(corpus.comments) || corpus.comments.length < 400) {
    throw new Error(`语料条数不足 400：${corpus.comments?.length ?? 0}`);
  }
  return {
    comments: corpus.comments,
    whitelistHosts: whitelist.hosts,
    whitelist,
    corpusMeta: { count: corpus.count ?? corpus.comments.length, batchWindowSize: corpus.batchWindowSize ?? 200, schema: corpus.schema },
  };
}
