export interface AnnotationSource {
  url: string;
  label: string;
}

export type BlockType = 'paragraph' | 'blockquote';

export type SourceStatus = 'accepted' | 'relative' | 'bad-protocol' | 'foreign-host' | 'malformed-absolute';

export interface AnnotationEntry {
  annotationId: string;
  sourceId: string;
  location: string;
  lesionType: string;
  description: string;
  blockTypes: BlockType[];
  sources: AnnotationSource[];
  sourceStatus: SourceStatus;
  reviewerSignature: string;
  published: boolean;
  declaredEmpty: boolean;
  declaredSingleSource: boolean;
  duplicateControls: boolean;
  nestedStructure: boolean;
}

export interface CorpusDocument {
  schemaVersion: number;
  count: number;
  entries: AnnotationEntry[];
}

export interface HostPolicy {
  version: number;
  registry: {
    endpoint: string;
    hosts: string[];
    allowSameOrigin: boolean;
  };
  sources: {
    protocols: string[];
    hosts: string[];
  };
}

export type SubmissionStatus = 'idle' | 'queued' | 'inflight' | 'registered' | 'rejected' | 'failed';

export interface FormEntry {
  name: string;
  value: string;
}

export interface SubmissionSnapshot {
  annotationId: string;
  fields: FormEntry[];
  target: string;
  idempotencyKey: string;
}

export interface CaptureResult {
  snapshot: SubmissionSnapshot | null;
  fields: FormEntry[];
  target: string;
  targetAllowed: boolean;
  targetError: string;
  sourceErrors: string[];
  mismatchCount: number;
  fieldCount: number;
}
