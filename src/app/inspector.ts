import { controller, type BatchRunReport } from './controller';
import type { DocSignature } from '../core/layout';

export interface BrailleProofApi {
  openDoc: (docId: string) => Promise<{ docId: string; cells: number; units: number }>;
  getSignature: () => DocSignature | null;
  getCurrentDocId: () => string | null;
  runBatch: () => Promise<BatchRunReport>;
  getFirstReadableMs: () => number | null;
  getBatchInteractiveMs: () => number | null;
}

declare global {
  interface Window {
    __brailleProof?: BrailleProofApi;
    __firstReadableMs?: number;
    __batchInteractiveMs?: number;
  }
}

export function installInspector(): void {
  window.__brailleProof = {
    async openDoc(docId: string) {
      const loaded = await controller.openDoc(docId);
      return {
        docId: loaded.doc.docId,
        cells: loaded.resolved.stats.cellCount,
        units: loaded.resolved.stats.unitCount,
      };
    },
    getSignature() {
      return controller.getSnapshot().current?.signature ?? null;
    },
    getCurrentDocId() {
      return controller.getSnapshot().current?.doc.docId ?? null;
    },
    runBatch() {
      return controller.runBatch();
    },
    getFirstReadableMs() {
      return window.__firstReadableMs ?? controller.getSnapshot().firstReadableMs;
    },
    getBatchInteractiveMs() {
      return window.__batchInteractiveMs ?? controller.getSnapshot().batchInteractiveMs;
    },
  };
}
