import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { IncrementalPhraseParser, parsePhrases } from '../src/parser';
import { normalizeProgress, resolveProgress } from '../src/progress';

const shortScore = readFileSync(new URL('../data/score-short.txt', import.meta.url), 'utf8');
const longScore = readFileSync(new URL('../data/score-400k.txt', import.meta.url), 'utf8');

describe('short score parser', () => {
  it('keeps phrase ids, literals, and measure numbers', () => {
    const phrases = parsePhrases(shortScore);
    expect(phrases).toHaveLength(3);
    expect(phrases.map((phrase) => phrase.id)).toEqual(['phrase-a', 'phrase-b', 'phrase-c']);
    expect(phrases.map((phrase) => phrase.title)).toEqual(['主题呈示', '对答发展', '合奏收束']);
    expect(phrases[0].startMeasure).toBe(1);
    expect(phrases[0].endMeasure).toBe(2);
    expect(phrases[1].startMeasure).toBe(9);
    expect(phrases[1].endMeasure).toBe(16);
    expect(phrases[1].startMarker).toBe('起 · B');
    expect(phrases[1].endMarker).toBe('止 · B');
    expect(phrases[0].text).toContain('~ B4 A4');
    expect(phrases[0].hasTie).toBe(true);
  });

  it('does not emit phrases for empty lines', () => {
    const phrases = parsePhrases('\n\n   \n\n@@phrase id=only title="唯一"\n[1] S: C4 D4 E4\n\n\n');
    expect(phrases).toHaveLength(1);
    expect(phrases[0].id).toBe('only');
  });

  it('keeps a tie continuation in the phrase where the tie starts', () => {
    const phrases = parsePhrases(
      '@@phrase id=tied title="连音"\n[1] S: C4 D4 E4 ~\n\n~ F4 G4\n[2] A: C3 D3\n\n@@phrase id=next title="下一句"\n[3] S: C5',
    );
    expect(phrases).toHaveLength(2);
    expect(phrases[0].text).toContain('~ F4 G4');
    expect(phrases[0].hasTie).toBe(true);
    expect(phrases[1].id).toBe('next');
  });

  it('splits a single very long line at measure markers without renumbering', () => {
    const measures = Array.from({ length: 2200 }, (_, index) => `[${index + 1}] S: C4 D4 E4 F4`).join(' ');
    const phrases = parsePhrases(`@@phrase id=long-line title="单行"\n${measures}`);
    expect(phrases.length).toBeGreaterThan(1);
    const numbers = phrases.flatMap((phrase) => phrase.measures.map((measure) => measure.number));
    for (let index = 1; index < numbers.length; index += 1) {
      expect(numbers[index]).toBeGreaterThanOrEqual(numbers[index - 1]);
    }
    expect(phrases[0].startMeasure).toBe(1);
    expect(phrases.at(-1)?.endMeasure).toBe(2200);
  });

  it('accepts JSON phrase data and an embedded progress position', () => {
    const source = JSON.stringify({
      progress: { phraseId: 'b', measure: 4 },
      phrases: [
        { id: 'a', title: 'A', text: '[1] S: C4', startMeasure: 1, endMeasure: 1 },
        { id: 'b', title: 'B', text: '[4] S: D4', startMeasure: 4, endMeasure: 4 },
      ],
    });
    const parser = new IncrementalPhraseParser(source);
    expect(parser.embeddedProgress).toEqual({ phraseId: 'b', measure: 4 });
    const first = parser.next();
    const second = parser.next();
    expect(first?.id).toBe('a');
    expect(second?.id).toBe('b');
    expect(parser.next()).toBeNull();
  });
});

describe('400 KiB fixture', () => {
  it('keeps the short fixture at the 1 KiB boundary', () => {
    expect(Buffer.byteLength(shortScore, 'utf8')).toBe(1024);
  });

  it('stays within the stated size and renders every phrase incrementally', () => {
    expect(Buffer.byteLength(longScore, 'utf8')).toBeLessThanOrEqual(400 * 1024);
    const parser = new IncrementalPhraseParser(longScore);
    const phrases = [];
    let phrase = parser.next();
    while (phrase) {
      phrases.push(phrase);
      phrase = parser.next();
    }
    expect(phrases.length).toBeGreaterThan(500);
    expect(phrases[0].id).toBe('phrase-a');
    expect(phrases[1].id).toBe('phrase-b');
    expect(phrases[1].startMeasure).toBe(9);
    expect(phrases[1].endMeasure).toBe(16);
    expect(phrases.every((item) => item.startMeasure >= 1 && item.endMeasure >= item.startMeasure)).toBe(true);
  });
});

describe('progress persistence', () => {
  it('uses the phrase id, not the phrase ordinal, and keeps the measure', () => {
    const original = parsePhrases(shortScore);
    const pasted = parsePhrases(shortScore);
    const previous = normalizeProgress({ phraseId: 'phrase-b', measure: 13 });
    expect(previous).not.toBeNull();
    const resolution = resolveProgress(previous!, pasted);
    expect(resolution.state).toBe('restored');
    if (resolution.state === 'restored') {
      expect(resolution.phrase.id).toBe('phrase-b');
      expect(resolution.measure).toBe(13);
      expect(original[1].id).toBe(resolution.phrase.id);
    }
  });

  it('reports a missing phrase instead of silently moving to another phrase', () => {
    const resolution = resolveProgress({ phraseId: 'phrase-z', measure: 22 }, parsePhrases(shortScore));
    expect(resolution.state).toBe('missing');
    expect(resolution.measure).toBe(22);
  });
});

describe('single-line phrase markers', () => {
  it('recognizes phrase headers embedded in one physical line', () => {
    const line = '@@phrase id=a title="甲" [1] S: C4 D4 【乐句 b · 乙】 [3] A: E4 F4 [4] T: G4 A4';
    const phrases = parsePhrases(line);
    expect(phrases).toHaveLength(2);
    expect(phrases[0].id).toBe('a');
    expect(phrases[0].startMeasure).toBe(1);
    expect(phrases[1].startMeasure).toBe(3);
    expect(phrases[1].endMeasure).toBe(4);
  });
});
