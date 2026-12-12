export type ScopeTag = "public" | "internal" | "undeclared";

export type ResourceKind =
  | "page"
  | "style"
  | "script"
  | "debug-map"
  | "build-manifest"
  | "original"
  | "other";

export type ExposureCategory =
  | "debug-map"
  | "source-content"
  | "internal-path"
  | "internal-preview";

export type Disposition = "resolved" | "open" | "review-required";

export type RemediationAction = "publish" | "sanitize" | "remove" | "withhold";

export interface DeclarationEntry {
  /** POSIX path or glob relative to the hosted root. */
  resource: string;
  scope: "public" | "internal";
  kind: ResourceKind;
  owner: string | null;
  sourceLine: number;
  order: number;
}

export interface Declaration {
  path: string;
  entries: DeclarationEntry[];
  unmatchedEntries: string[];
}

export interface DetectedExposure {
  /** Byte offset of the exposure value/reference in the resource, inclusive. */
  byteStart: number;
  /** Byte offset of the exposure value/reference in the resource, exclusive. */
  byteEnd: number;
  /** Broader range removed from the public copy, inclusive. */
  redactionByteStart: number;
  /** Broader range removed from the public copy, exclusive. */
  redactionByteEnd: number;
  category: ExposureCategory;
  pattern: string;
  value: string;
}

export interface SegmentRecord {
  resource: string;
  segmentIndex: number;
  /** Inclusive byte offset in the resource. */
  byteStart: number;
  /** Exclusive byte offset in the resource. */
  byteEnd: number;
  exposureIds: string[];
}

export interface ExposureRecord extends DetectedExposure {
  id: string;
  resource: string;
  resourceKind: ResourceKind;
  scope: ScopeTag;
  owner: string | null;
  disposition: Disposition;
  availableAfter: boolean;
  action: RemediationAction;
  attribution: {
    sourceResource: string;
    sourceByteStart: number;
    sourceByteEnd: number;
  };
  segment: {
    index: number;
    byteStart: number;
    byteEnd: number;
  };
}

export interface ResourceSummary {
  resource: string;
  size: number;
  sha256: string;
  kind: ResourceKind;
  scope: ScopeTag;
  owner: string | null;
  segmentCount: number;
  exposureCount: number;
  byCategory: Record<ExposureCategory, number>;
  byDisposition: Record<Disposition, number>;
  coverageComplete: boolean;
  publicAfter: boolean;
  action: RemediationAction;
}

export interface ScanCallbacks {
  onSegment?: (segment: SegmentRecord) => void | Promise<void>;
  onMergedResource?: (resource: ResourceSummary) => void | Promise<void>;
}

export interface ScanOptions extends ScanCallbacks {
  /** Called once the selected resource count is known, before scanning. */
  onPlan?: (plan: { resourceCount: number }) => void | Promise<void>;
  /** Bytes per coverage segment. A value >= file size means whole-file mode. */
  chunkSize?: number;
  /** Look-ahead used so a token crossing a segment boundary is still found once. */
  overlapBytes?: number;
  declaration?: Declaration;
  ownerMap?: ReadonlyMap<string, string>;
  includeResource?: (resource: string, kind: ResourceKind) => boolean;
}

export interface LocatedExposure extends DetectedExposure {
  resource: string;
  resourceKind: ResourceKind;
  segmentIndex: number;
}

export interface ScanResourceResult {
  summary: ResourceSummary;
  exposures: LocatedExposure[];
}

export interface ScanTreeResult {
  resources: ResourceSummary[];
  exposures: LocatedExposure[];
  totalBytes: number;
  segmentCount: number;
  peakSegmentBufferRecords: number;
}

export interface AuditCheck {
  name: string;
  ok: boolean;
  expected: number | string | boolean | null;
  actual: number | string | boolean | null;
  detail: string;
}

export interface AuditMetrics {
  totalBytes: number;
  resourceCount: number;
  exposureCount: number;
  finalExposureCount: number;
  debugMapsAvailable: number;
  reconstructableSourceResources: number;
  internalPathOrPreviewResources: number;
  undeclaredExposureCount: number;
  undeclaredExposureWithoutReview: number;
  duplicateMergedRecords: number;
  resolvedButStillAvailable: number;
  publicOriginalSymmetricDifference: number;
  publicOriginalMisclassificationRatio: number;
  intermediatePeakSegmentRecords: number;
  segmentCoverageComplete: boolean;
  resourceSummaryExposureMismatches: number;
  segmentExposureReferenceMismatches: number;
  duplicateSegmentExposureRefs: number;
}

export interface AuditReport {
  schemaVersion: 1;
  hostRoot: string;
  declarationPath: string;
  chunking: {
    chunkSize: number;
    overlapBytes: number;
    mode: "whole-file" | "segmented";
  };
  totals: {
    resourceCount: number;
    totalBytes: number;
    segmentCount: number;
    exposureCount: number;
    byCategory: Record<ExposureCategory, number>;
    byScope: Record<ScopeTag, number>;
    byDisposition: Record<Disposition, number>;
  };
  resources: ResourceSummary[];
  declaration: {
    entryCount: number;
    publicResourceCount: number;
    internalResourceCount: number;
    unmatchedEntries: string[];
  };
  publicOutput: {
    root: string;
    resourceCount: number;
    totalBytes: number;
    resources: string[];
    readOnly: boolean;
  };
  metrics: AuditMetrics;
  checks: AuditCheck[];
  release: {
    allowed: boolean;
    reasons: string[];
  };
  artifacts: {
    segments: string;
    exposures: string;
    ownerTasks: string;
    publicManifest: string;
  };
}

export interface PerformanceReport {
  totalBytes: number;
  elapsedMs: number;
  throughputMiBps: number;
  peakRssMiB: number;
  chunkSize: number;
  intermediatePeakSegmentRecords: number;
  selectedBudget: "12MiB" | "48MiB";
  budget: {
    maxBytes: number;
    minThroughputMiBps: number;
    maxPeakRssMiB: number;
  };
  checks: AuditCheck[];
}

export const EXPOSURE_CATEGORIES: readonly ExposureCategory[] = [
  "debug-map",
  "source-content",
  "internal-path",
  "internal-preview",
] as const;

export const EMPTY_CATEGORY_COUNTS = (): Record<ExposureCategory, number> => ({
  "debug-map": 0,
  "source-content": 0,
  "internal-path": 0,
  "internal-preview": 0,
});

export const EMPTY_DISPOSITION_COUNTS = (): Record<Disposition, number> => ({
  resolved: 0,
  open: 0,
  "review-required": 0,
});
