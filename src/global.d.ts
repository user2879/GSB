import type { NurseryApp, NurseryAppMetrics } from './app';
import type { StaticAssetCache } from './assets';
import type { NurseryIndex } from './data';
import type { DerivedWater, NurseryData } from './types';

declare global {
  interface Window {
    __nurseryApp?: {
      data: NurseryData;
      index: NurseryIndex;
      app: NurseryApp;
      assets: StaticAssetCache;
      metrics: NurseryAppMetrics;
      switchView: (periodId: string, zoneId: string) => Promise<void>;
      getViewState: () => ReturnType<NurseryApp['getViewState']>;
      getWater: (pondId: string, periodId: string) => DerivedWater | undefined;
      assetSnapshot: () => ReturnType<StaticAssetCache['snapshot']>;
    };
    __nurseryTest?: Window['__nurseryApp'];
  }
}

export {};
