export interface PageRecord {
  id: number;
  stationId: number;
  code: string;
  name: string;
  stake: number;
  time: number;
  seq: number;
  water: number;
  gate: number; // NaN 表示闸门开度缺失
}

export type WorkerRequest =
  | {
      kind: 'load';
      dataset: string;
      dataUrl: string;
      metaUrl: string;
    }
  | {
      kind: 'query';
      queryId: number;
      hasStation: boolean;
      stationId: number;
      hasStakeMin: boolean;
      stakeMin: number;
      hasStakeMax: boolean;
      stakeMax: number;
      hasTimeMin: boolean;
      timeMin: number;
      hasTimeMax: boolean;
      timeMax: number;
    }
  | {
      kind: 'page';
      queryId: number;
      offset: number;
      limit: number;
    };

export type WorkerResponse =
  | {
      kind: 'ready';
      dataset: string;
      stationCount: number;
      recordCount: number;
      timeMin: number;
      timeMax: number;
      stations: { id: number; code: string; name: string; stakeMin: number; stakeMax: number }[];
      fromCache: boolean;
      loadMs: number;
    }
  | {
      kind: 'load-error';
      message: string;
    }
  | {
      kind: 'query-result';
      queryId: number;
      total: number;
      elapsedMs: number;
    }
  | {
      kind: 'page-result';
      queryId: number;
      offset: number;
      records: PageRecord[];
    };
