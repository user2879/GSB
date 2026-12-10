import type { PasteMetrics, Phrase, ProgressPosition, StatusSnapshot } from './types';

declare global {
  interface Window {
    __practicePage: {
      ready: boolean;
      version: string;
      ingestText: (text: string, source?: string) => void;
      loadShortSample: () => void;
      loadLongSample: () => Promise<void>;
      getPhrases: () => Phrase[];
      getProgress: () => ProgressPosition | null;
      setProgress: (phraseId: string, measure: number) => boolean;
      getStatus: () => StatusSnapshot;
      getMetrics: () => PasteMetrics;
      interrupt: () => void;
    };
    __practiceMetrics: PasteMetrics & {
      interactiveMs: number | null;
      interactionSamples: number[];
      firstPhraseSelector: string | null;
      errors: string[];
    };
  }
}
