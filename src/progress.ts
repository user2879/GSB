import type { Phrase, ProgressPosition, ProgressResolution } from './types';

export function normalizeProgress(value: unknown): ProgressPosition | null {
  if (!value || typeof value !== 'object') return null;
  const record = value as Record<string, unknown>;
  const idValue = record.phraseId ?? record.phrase_id ?? record.phrase ?? record.id;
  const measureValue = record.measure ?? record.measureNumber ?? record.measure_number ?? record.bar ?? record.position;
  if (typeof idValue !== 'string' || !idValue.trim()) return null;
  const measure = Math.trunc(Number(measureValue));
  if (!Number.isFinite(measure) || measure < 1) return null;
  return {
    phraseId: idValue.trim(),
    measure,
    title: typeof record.title === 'string' ? record.title : undefined,
  };
}

export function resolveProgress(
  previous: ProgressPosition,
  phrases: Phrase[],
): ProgressResolution {
  const phrase = phrases.find((candidate) => candidate.id === previous.phraseId);
  if (!phrase) {
    return { state: 'missing', previous, measure: previous.measure };
  }

  return {
    state: 'restored',
    phrase,
    previous,
    measure: previous.measure,
  };
}

export function initialProgress(phrases: Phrase[]): ProgressResolution | null {
  const phrase = phrases[0];
  if (!phrase) return null;
  return {
    state: 'initial',
    phrase,
    measure: phrase.startMeasure,
  };
}
