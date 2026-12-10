import { describe, expect, it } from 'vitest';
import { renderToStaticMarkup } from 'react-dom/server';
import { createElement } from 'react';
import { TranscriptionPane } from '../src/components/TranscriptionPane';
import { loadTranscription, navigation } from '../src/data/transcriptions';
import arP1 from '../src/data/transcriptions/ar/p1.json';
import arP2 from '../src/data/transcriptions/ar/p2.json';
import arP3 from '../src/data/transcriptions/ar/p3.json';
import heP1 from '../src/data/transcriptions/he/p1.json';
import heP2 from '../src/data/transcriptions/he/p2.json';
import heP3 from '../src/data/transcriptions/he/p3.json';

const resources: Record<string, Record<string, { paragraphs: { n: string; text: string }[] }>> = {
  ar: { p1: arP1, p2: arP2, p3: arP3 },
  he: { p1: heP1, p2: heP2, p3: heP3 }
};

function extractParagraphs(markup: string): { n: string; text: string }[] {
  const out: { n: string; text: string }[] = [];
  const blockRe = /data-n="([^"]+)"[^>]*>.*?<span class="pnum">[^<]*<\/span><span class="ptext">([^<]*)<\/span>/gs;
  let m: RegExpExecArray | null;
  while ((m = blockRe.exec(markup)) !== null) {
    out.push({ n: m[1], text: m[2] });
  }
  return out;
}

describe('transcription rendering fidelity', () => {
  for (const lang of ['ar', 'he']) {
    for (const page of navigation.pages) {
      it(`renders ${lang}/${page.id} paragraphs complete and in order (paragraph view)`, async () => {
        const t = await loadTranscription(page.id, lang);
        const markup = renderToStaticMarkup(
          createElement(TranscriptionPane, { transcription: t, language: lang, view: 'paragraphs' })
        );
        const rendered = extractParagraphs(markup);
        const expected = resources[lang][page.id].paragraphs;
        expect(rendered.length).toBe(expected.length);
        rendered.forEach((p, i) => {
          expect(p.n).toBe(expected[i].n);
          expect(p.text).toBe(expected[i].text);
        });
      });

      it(`renders ${lang}/${page.id} paragraphs complete and in order (continuous view)`, async () => {
        const t = await loadTranscription(page.id, lang);
        const markup = renderToStaticMarkup(
          createElement(TranscriptionPane, { transcription: t, language: lang, view: 'continuous' })
        );
        const rendered = extractParagraphs(markup);
        const expected = resources[lang][page.id].paragraphs;
        expect(rendered.map((p) => p.n)).toEqual(expected.map((p) => p.n));
        expect(rendered.map((p) => p.text)).toEqual(expected.map((p) => p.text));
      });
    }
  }
});

describe('resource integrity', () => {
  it('keeps paragraph numbering continuous across adjacent pages of the volume', () => {
    const arNums = [arP1, arP2, arP3].flatMap((p) => p.paragraphs.map((x) => x.n));
    expect(arNums).toEqual(['١','٢','٣','٤','٥','٦','٧','٨','٩','١٠','١١','١٢','١٣','١٤','١٥','١٦','١٧','١٨','١٩','٢٠','٢١','٢٢','٢٣','٢٤']);
    const heNums = [heP1, heP2, heP3].flatMap((p) => p.paragraphs.map((x) => x.n));
    expect(heNums).toEqual(['א','ב','ג','ד','ה','ו','ז','ח','ט','י','יא','יב','יג','יד','טו','טז','יז','יח','יט','כ','כא','כב','כג','כד']);
  });

  it('preserves editorial marks and inline numerals verbatim', () => {
    const all = [arP1, arP2, arP3, heP1, heP2, heP3].flatMap((p) => p.paragraphs.map((x) => x.text));
    expect(all.some((t) => t.includes('⟨') && t.includes('⟩'))).toBe(true);
    expect(all.some((t) => t.includes('[…]'))).toBe(true);
    expect(all.some((t) => t.includes('٤٨٧'))).toBe(true);
    expect(all.some((t) => t.includes('תתקפ״ז'))).toBe(true);
  });

  it('declares a valid navigation chain over all pages', () => {
    navigation.pages.forEach((page, i) => {
      expect(page.prev).toBe(i === 0 ? null : navigation.pages[i - 1].id);
      expect(page.next).toBe(i === navigation.pages.length - 1 ? null : navigation.pages[i + 1].id);
      expect(page.languages).toContain('ar');
      expect(page.languages).toContain('he');
    });
  });
});
