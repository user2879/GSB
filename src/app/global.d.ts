import type { GSBStationApi } from './main.js';

declare global {
  interface Window {
    GSB?: GSBStationApi;
    __GSB_SECURITY__?: {
      scriptExecEvents: number;
      dialogs: string[];
      canaryHits: string[];
      requests: Array<{ url: string; host: string; allowed: boolean }>;
    };
  }
}

export {};
