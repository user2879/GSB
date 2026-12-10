import navJson from './navigation.json';
import arP1 from './transcriptions/ar/p1.json';
import heP1 from './transcriptions/he/p1.json';

export interface Paragraph {
  n: string;
  text: string;
}

export interface Transcription {
  pageId: string;
  language: string;
  paragraphs: Paragraph[];
}

export interface PageEntry {
  id: string;
  folio: string;
  image: string;
  languages: string[];
  prev: string | null;
  next: string | null;
}

export interface Navigation {
  volume: string;
  title: string;
  defaultLanguage: string;
  languages: { id: string; label: string; dir: string }[];
  pages: PageEntry[];
}

export const navigation = navJson as Navigation;

const firstPageTranscriptions: Record<string, Transcription> = {
  ar: arP1 as Transcription,
  he: heP1 as Transcription
};

const lazyTranscriptions: Record<string, Record<string, () => Promise<{ default: Transcription }>>> = {
  p2: {
    ar: () => import('./transcriptions/ar/p2.json'),
    he: () => import('./transcriptions/he/p2.json')
  },
  p3: {
    ar: () => import('./transcriptions/ar/p3.json'),
    he: () => import('./transcriptions/he/p3.json')
  }
};

export function getPage(pageId: string): PageEntry {
  const page = navigation.pages.find((p) => p.id === pageId);
  if (!page) throw new Error(`unknown page: ${pageId}`);
  return page;
}

export async function loadTranscription(pageId: string, language: string): Promise<Transcription> {
  const firstPageId = navigation.pages[0].id;
  if (pageId === firstPageId) {
    const local = firstPageTranscriptions[language];
    if (local) return local;
  }
  const loader = lazyTranscriptions[pageId]?.[language];
  if (!loader) throw new Error(`no transcription for ${pageId}/${language}`);
  const mod = await loader();
  return mod.default;
}
