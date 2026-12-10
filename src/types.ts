export interface ScoreMeasure {
  number: number;
  label: string;
  text: string;
}

export interface Phrase {
  id: string;
  index: number;
  ordinalLabel: string;
  title: string;
  headline: string;
  startMeasure: number;
  endMeasure: number;
  startMarker: string;
  endMarker: string;
  measures: ScoreMeasure[];
  text: string;
  voices: string[];
  hasTie: boolean;
  tieFromPrevious: boolean;
}

export interface ProgressPosition {
  phraseId: string;
  measure: number;
  title?: string;
}

export type ProgressResolution =
  | {
      state: 'restored';
      phrase: Phrase;
      previous: ProgressPosition;
      measure: number;
    }
  | {
      state: 'missing';
      previous: ProgressPosition;
      measure: number;
    }
  | {
      state: 'initial';
      phrase: Phrase;
      measure: number;
    };

export interface PasteMetrics {
  acceptedAt: number;
  firstPhraseMs: number | null;
  completeMs: number | null;
  maxVisibleGapMs: number;
  lastVisibleChangeAt: number;
  parsedPhrases: number;
  renderedPhrases: number;
}

export interface StatusSnapshot {
  phase: 'idle' | 'receiving' | 'parsing' | 'rendering' | 'complete' | 'error';
  text: string;
  bytes: number;
  parsed: number;
  rendered: number;
  total: number | null;
  firstPhraseMs: number | null;
  completeMs: number | null;
}

export interface PhraseSegmentFile {
  corpus: string;
  byteSize: number;
  phrases: Array<Pick<Phrase,
    'id' | 'title' | 'startMeasure' | 'endMeasure' | 'startMarker' | 'endMarker'
  >>;
}
