import type { LocatedExposure, ScanTreeResult } from "./types.js";
import { scanTree } from "./scanner.js";

export interface ScanModeResult {
  mode: string;
  chunkSize: number;
  resourceCount: number;
  totalBytes: number;
  segmentCount: number;
  exposureCount: number;
  fingerprints: string[];
}

export interface ComparisonResult {
  ok: boolean;
  differenceCount: number;
  expectedRecords: number;
  modes: ScanModeResult[];
  differences: Array<{
    mode: string;
    onlyIn: "baseline" | "mode";
    record: string;
  }>;
}

function exposureFingerprint(exposure: LocatedExposure): string {
  return [
    exposure.resource,
    exposure.byteStart,
    exposure.byteEnd,
    exposure.category,
    exposure.pattern,
    exposure.resource,
  ].join("\0");
}

function summarize(mode: string, chunkSize: number, scan: ScanTreeResult): ScanModeResult {
  const fingerprints = scan.exposures.map(exposureFingerprint).sort();
  return {
    mode,
    chunkSize,
    resourceCount: scan.resources.length,
    totalBytes: scan.totalBytes,
    segmentCount: scan.segmentCount,
    exposureCount: fingerprints.length,
    fingerprints,
  };
}

export async function compareScanModes(
  hostRoot: string,
  modes: Array<{ name: string; chunkSize: number; overlapBytes?: number }>,
): Promise<ComparisonResult> {
  if (modes.length < 2) throw new Error("At least two scan modes are required");
  const scans: ScanModeResult[] = [];
  for (const mode of modes) {
    const result = await scanTree(hostRoot, {
      chunkSize: mode.chunkSize,
      ...(mode.overlapBytes !== undefined ? { overlapBytes: mode.overlapBytes } : {}),
    });
    scans.push(summarize(mode.name, mode.chunkSize, result));
  }
  const baseline = scans[0]!;
  const baselineSet = new Set(baseline.fingerprints);
  const differences: ComparisonResult["differences"] = [];
  let union = new Set(baseline.fingerprints);
  for (const scan of scans.slice(1)) {
    const scanSet = new Set(scan.fingerprints);
    for (const record of baselineSet) {
      if (!scanSet.has(record)) differences.push({ mode: scan.mode, onlyIn: "baseline", record });
    }
    for (const record of scanSet) {
      if (!baselineSet.has(record)) differences.push({ mode: scan.mode, onlyIn: "mode", record });
    }
    union = new Set([...union, ...scanSet]);
  }
  return {
    ok: differences.length === 0,
    differenceCount: differences.length,
    expectedRecords: union.size,
    modes: scans,
    differences,
  };
}
