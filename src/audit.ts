import fs from "node:fs/promises";
import path from "node:path";
import type {
  AuditCheck,
  AuditMetrics,
  AuditReport,
  Declaration,
  Disposition,
  ExposureCategory,
  ExposureRecord,
  PerformanceReport,
  ResourceSummary,
  ScanTreeResult,
  ScopeTag,
  SegmentRecord,
} from "./types.js";
import {
  EMPTY_CATEGORY_COUNTS,
  EMPTY_DISPOSITION_COUNTS,
} from "./types.js";
import { DEFAULT_CHUNK_SIZE, DEFAULT_OVERLAP_BYTES, assertSafeOutputPath } from "./util.js";
import { markUnmatchedEntries, parseDeclarationFile } from "./declaration.js";
import { scanTree } from "./scanner.js";
import {
  actionForResource,
  buildConvergedPublicTree,
  buildExposureRecords,
  exposureKey,
  loadOwnerMap,
  makeTreeWritable,
  publicAvailabilityMetrics,
  writeOwnerTasksMarkdown,
} from "./converge.js";

export interface AuditOptions {
  hostRoot: string;
  declarationPath: string;
  outDir: string;
  publicOut: string;
  chunkSize?: number;
  overlapBytes?: number;
  ownersPath?: string;
}

export interface AuditResult {
  report: AuditReport;
  performance: PerformanceReport;
  segmentsPath: string;
  exposuresPath: string;
}

async function writeJson(filePath: string, value: unknown): Promise<void> {
  await fs.writeFile(filePath, `${JSON.stringify(value, null, 2)}\n`, "utf8");
}

function duplicateKeyCount<T extends { resource: string; category: string; byteStart: number; byteEnd: number }>(
  records: T[],
): number {
  const seen = new Set<string>();
  let duplicates = 0;
  for (const record of records) {
    const key = exposureKey(record);
    if (seen.has(key)) duplicates += 1;
    else seen.add(key);
  }
  return duplicates;
}

function makeCheck(
  name: string,
  ok: boolean,
  expected: number | string | boolean | null,
  actual: number | string | boolean | null,
  detail: string,
): AuditCheck {
  return { name, ok, expected, actual, detail };
}

function mergedExposureMismatchCount(
  resources: ResourceSummary[],
  exposures: ExposureRecord[],
): number {
  const counts = new Map<string, number>();
  for (const exposure of exposures) counts.set(exposure.resource, (counts.get(exposure.resource) ?? 0) + 1);
  let mismatches = 0;
  for (const resource of resources) {
    if ((counts.get(resource.resource) ?? 0) !== resource.exposureCount) mismatches += 1;
  }
  return mismatches;
}

function totalsByDisposition(exposures: ExposureRecord[]): Record<Disposition, number> {
  const counts = EMPTY_DISPOSITION_COUNTS();
  for (const exposure of exposures) counts[exposure.disposition] += 1;
  return counts;
}

function totalsByCategory(exposures: ExposureRecord[]): Record<ExposureCategory, number> {
  const counts = EMPTY_CATEGORY_COUNTS();
  for (const exposure of exposures) counts[exposure.category] += 1;
  return counts;
}

function totalsByScope(exposures: ExposureRecord[]): Record<ScopeTag, number> {
  const counts: Record<ScopeTag, number> = { public: 0, internal: 0, undeclared: 0 };
  for (const exposure of exposures) counts[exposure.scope] += 1;
  return counts;
}

interface SegmentScanAudit {
  scan: ScanTreeResult;
  referencedExposureIds: Map<string, Set<string>>;
  duplicateSegmentExposureRefs: number;
  peakBufferedSegmentRecords: number;
}

async function writeSegmentsFile(
  filePath: string,
  hostRoot: string,
  declaration: Declaration,
  owners: ReadonlyMap<string, string>,
  chunkSize: number,
  overlapBytes: number,
): Promise<SegmentScanAudit> {
  const handle = await fs.open(filePath, "w");
  const referencedExposureIds = new Map<string, Set<string>>();
  let duplicateSegmentExposureRefs = 0;
  let writeBuffer = "";
  let writeBytes = 0;
  let bufferedSegmentRecords = 0;
  let peakBufferedSegmentRecords = 0;
  let flushAtRecords = 1;
  async function flush(): Promise<void> {
    if (!writeBuffer) return;
    await handle.write(writeBuffer, null, "utf8");
    writeBuffer = "";
    writeBytes = 0;
    bufferedSegmentRecords = 0;
  }
  try {
    const scan = await scanTree(hostRoot, {
      chunkSize,
      overlapBytes,
      declaration,
      ownerMap: owners,
      onPlan: ({ resourceCount }) => {
        flushAtRecords = Math.max(1, Math.min(64, resourceCount * 2 - 2));
      },
      onSegment: async (segment: SegmentRecord) => {
        let refs = referencedExposureIds.get(segment.resource);
        if (!refs) {
          refs = new Set();
          referencedExposureIds.set(segment.resource, refs);
        }
        for (const id of segment.exposureIds) {
          if (refs.has(id)) duplicateSegmentExposureRefs += 1;
          else refs.add(id);
        }
        const line = `${JSON.stringify(segment)}\n`;
        writeBuffer += line;
        writeBytes += Buffer.byteLength(line);
        bufferedSegmentRecords += 1;
        peakBufferedSegmentRecords = Math.max(peakBufferedSegmentRecords, bufferedSegmentRecords);
        if (bufferedSegmentRecords >= flushAtRecords) await flush();
      },
    });
    return {
      scan,
      referencedExposureIds,
      duplicateSegmentExposureRefs,
      peakBufferedSegmentRecords,
    };
  } finally {
    await flush();
    await handle.close();
  }
}

export async function runAudit(options: AuditOptions): Promise<AuditResult> {
  const startedAt = process.hrtime.bigint();
  const hostRoot = path.resolve(options.hostRoot);
  const outDir = path.resolve(options.outDir);
  const publicOut = path.resolve(options.publicOut);
  const declarationPath = path.resolve(options.declarationPath);
  const chunkSize = options.chunkSize ?? DEFAULT_CHUNK_SIZE;
  const overlapBytes = options.overlapBytes ?? DEFAULT_OVERLAP_BYTES;
  assertSafeOutputPath(outDir, [hostRoot, declarationPath]);
  assertSafeOutputPath(publicOut, [hostRoot, declarationPath, outDir]);

  const declaration = await parseDeclarationFile(declarationPath);
  let ownersPath = options.ownersPath;
  if (!ownersPath) {
    for (const candidate of ["build-manifest.json", "asset-manifest.json", "manifest.json"]) {
      const absolute = path.join(hostRoot, candidate);
      try {
        const info = await fs.stat(absolute);
        if (info.isFile()) {
          ownersPath = absolute;
          break;
        }
      } catch {
        // Try the next conventional manifest name.
      }
    }
  }
  const ownerMap = await loadOwnerMap(ownersPath);

  await makeTreeWritable(outDir);
  await makeTreeWritable(publicOut);
  await fs.rm(outDir, { recursive: true, force: true, maxRetries: 3 });
  await fs.rm(publicOut, { recursive: true, force: true, maxRetries: 3 });
  await fs.mkdir(outDir, { recursive: true, mode: 0o755 });
  await fs.mkdir(publicOut, { recursive: true, mode: 0o755 });

  const segmentsPath = path.join(outDir, "segments.ndjson");
  const exposuresPath = path.join(outDir, "exposures.ndjson");
  const tasksPath = path.join(outDir, "owner-tasks.md");
  const publicManifestPath = path.join(outDir, "public-manifest.json");
  const reportPath = path.join(outDir, "report.json");
  const performancePath = path.join(outDir, "performance.json");

  const segmentAudit = await writeSegmentsFile(
    segmentsPath,
    hostRoot,
    declaration,
    ownerMap.owners,
    chunkSize,
    overlapBytes,
  );
  const original = segmentAudit.scan;
  markUnmatchedEntries(declaration, original.resources.map((resource) => resource.resource));

  const expectedPublicResources = new Set(
    original.resources.filter((resource) => resource.scope === "public").map((resource) => resource.resource),
  );

  const copyResult = await buildConvergedPublicTree(hostRoot, publicOut, original.resources, original.exposures);
  const copiedPublicResources = new Set(copyResult.resources);
  const finalScan = await scanTree(publicOut, {
    // Availability verification does not need the reporting segment size. Reading
    // one file at a time avoids repeated open/read overhead while staying bounded
    // by the largest artifact (8 MiB).
    chunkSize: 2 ** 52,
    overlapBytes: 0,
    declaration,
    ownerMap: ownerMap.owners,
  });
  const finalKeys = new Set(
    finalScan.exposures.map((exposure) =>
      exposureKey({ ...exposure, resource: exposure.resource }),
    ),
  );

  const exposureRecords = buildExposureRecords(
    original.exposures,
    original.resources,
    declaration,
    ownerMap.owners,
    chunkSize,
    finalKeys,
  ).sort(
    (left, right) =>
      left.resource.localeCompare(right.resource) ||
      left.byteStart - right.byteStart ||
      left.byteEnd - right.byteEnd ||
      left.category.localeCompare(right.category),
  );

  const exposuresByResource = new Map<string, ExposureRecord[]>();
  for (const exposure of exposureRecords) {
    const group = exposuresByResource.get(exposure.resource);
    if (group) group.push(exposure);
    else exposuresByResource.set(exposure.resource, [exposure]);
  }

  const finalByResource = new Map(finalScan.resources.map((resource) => [resource.resource, resource]));
  const resources = original.resources.map((resource) => {
    const group = exposuresByResource.get(resource.resource) ?? [];
    const byCategory = EMPTY_CATEGORY_COUNTS();
    const byDisposition = EMPTY_DISPOSITION_COUNTS();
    for (const exposure of group) {
      byCategory[exposure.category] += 1;
      byDisposition[exposure.disposition] += 1;
    }
    return {
      ...resource,
      exposureCount: group.length,
      byCategory,
      byDisposition,
      publicAfter: copiedPublicResources.has(resource.resource),
      action: actionForResource(resource.scope, resource.kind, group.length),
    };
  });
  const resourceByName = new Map(resources.map((resource) => [resource.resource, resource]));

  await fs.writeFile(
    exposuresPath,
    exposureRecords.map((record) => `${JSON.stringify(record)}\n`).join(""),
    "utf8",
  );
  await fs.writeFile(tasksPath, writeOwnerTasksMarkdown(resources, exposureRecords), "utf8");

  const availability = publicAvailabilityMetrics(
    finalScan,
    expectedPublicResources,
    copiedPublicResources,
  );
  const duplicateMergedRecords = duplicateKeyCount(original.exposures);
  let resolvedButStillAvailable = 0;
  for (const exposure of exposureRecords) {
    if (exposure.disposition === "resolved" && finalKeys.has(exposureKey(exposure))) {
      resolvedButStillAvailable += 1;
    }
  }
  const undeclaredExposureWithoutReview = exposureRecords.filter(
    (exposure) => exposure.scope === "undeclared" && exposure.disposition !== "review-required",
  ).length;
  const segmentCoverageComplete =
    original.resources.every((resource) => resource.coverageComplete) &&
    original.resources.every((resource) => {
      const final = finalByResource.get(resource.resource);
      return resource.scope !== "public" || resource.kind === "debug-map" || final !== undefined;
    });
  let segmentExposureReferenceMismatches = 0;
  const resourceNames = new Set(original.resources.map((resource) => resource.resource));
  for (const resource of original.resources) {
    const detailIds = new Set(
      (exposuresByResource.get(resource.resource) ?? []).map((exposure) => exposure.id),
    );
    const segmentIds = segmentAudit.referencedExposureIds.get(resource.resource) ?? new Set<string>();
    if (
      detailIds.size !== segmentIds.size ||
      [...detailIds].some((id) => !segmentIds.has(id))
    ) {
      segmentExposureReferenceMismatches += 1;
    }
  }
  for (const resource of segmentAudit.referencedExposureIds.keys()) {
    if (!resourceNames.has(resource)) segmentExposureReferenceMismatches += 1;
  }

  const metrics: AuditMetrics = {
    totalBytes: original.totalBytes,
    resourceCount: original.resources.length,
    exposureCount: exposureRecords.length,
    finalExposureCount: finalScan.exposures.length,
    ...availability,
    undeclaredExposureCount: exposureRecords.filter((exposure) => exposure.scope === "undeclared").length,
    undeclaredExposureWithoutReview,
    duplicateMergedRecords,
    resolvedButStillAvailable,
    publicOriginalMisclassificationRatio:
      original.resources.length === 0
        ? 0
        : availability.publicOriginalSymmetricDifference / original.resources.length,
    intermediatePeakSegmentRecords:
      original.segmentCount === 0
        ? 0
        : Math.max(original.peakSegmentBufferRecords, 1 + segmentAudit.peakBufferedSegmentRecords),
    segmentCoverageComplete,
    resourceSummaryExposureMismatches: mergedExposureMismatchCount(resources, exposureRecords),
    segmentExposureReferenceMismatches,
    duplicateSegmentExposureRefs: segmentAudit.duplicateSegmentExposureRefs,
  };

  const checks: AuditCheck[] = [
    makeCheck("segment-coverage-complete", segmentCoverageComplete, true, segmentCoverageComplete, "Every resource is covered by adjacent [start,end) segments."),
    makeCheck("zero-final-exposures", metrics.finalExposureCount === 0, 0, metrics.finalExposureCount, "The converged public tree contains no detectable exposure."),
    makeCheck("zero-public-debug-maps", metrics.debugMapsAvailable === 0, 0, metrics.debugMapsAvailable, "No .map resource is retrievable from the public tree."),
    makeCheck("zero-reconstructable-sources", metrics.reconstructableSourceResources === 0, 0, metrics.reconstructableSourceResources, "No public resource embeds sourcesContent or is a source map."),
    makeCheck("zero-internal-path-resources", metrics.internalPathOrPreviewResources === 0, 0, metrics.internalPathOrPreviewResources, "No public resource contains a build-time internal path or preview address."),
    makeCheck("public-originals-match-declaration", metrics.publicOriginalMisclassificationRatio <= 0.03, "<= 0.03", metrics.publicOriginalMisclassificationRatio, "Symmetric difference between copied public resources and public declaration."),
    makeCheck("zero-duplicate-merged-records", metrics.duplicateMergedRecords === 0, 0, metrics.duplicateMergedRecords, "Merged records are unique by resource/category/byte range."),
    makeCheck("zero-resolved-but-available", metrics.resolvedButStillAvailable === 0, 0, metrics.resolvedButStillAvailable, "A resolved record must not remain reachable."),
    makeCheck("zero-undeclared-not-review-required", undeclaredExposureWithoutReview === 0, 0, undeclaredExposureWithoutReview, "Undeclared exposures must remain review-required."),
    makeCheck("zero-resource-summary-mismatch", metrics.resourceSummaryExposureMismatches === 0, 0, metrics.resourceSummaryExposureMismatches, "Per-resource totals equal merged detail records."),
    makeCheck("zero-segment-reference-mismatch", metrics.segmentExposureReferenceMismatches === 0, 0, metrics.segmentExposureReferenceMismatches, "Per-resource segment exposure IDs equal merged detail IDs."),
    makeCheck("zero-duplicate-segment-references", metrics.duplicateSegmentExposureRefs === 0, 0, metrics.duplicateSegmentExposureRefs, "An exposure ID is referenced by exactly one coverage segment."),
    makeCheck("bounded-intermediate-segments", metrics.intermediatePeakSegmentRecords <= metrics.resourceCount * 2, `<= ${metrics.resourceCount * 2}`, metrics.intermediatePeakSegmentRecords, "Bounded streaming batches plus the current segment never exceed 2x resource count."),
  ];

  const publicManifestResources = finalScan.resources
    .map((resource) => ({
      resource: resource.resource,
      size: resource.size,
      sha256: resource.sha256,
      kind: resource.kind,
    }))
    .sort((left, right) => left.resource.localeCompare(right.resource));
  await writeJson(publicManifestPath, {
    schemaVersion: 1,
    sourceDeclaration: declarationPath,
    resources: publicManifestResources,
  });

  const report: AuditReport = {
    schemaVersion: 1,
    hostRoot,
    declarationPath,
    chunking: {
      chunkSize,
      overlapBytes,
      mode: chunkSize >= Math.max(...original.resources.map((resource) => resource.size), 0) ? "whole-file" : "segmented",
    },
    totals: {
      resourceCount: original.resources.length,
      totalBytes: original.totalBytes,
      segmentCount: original.segmentCount,
      exposureCount: exposureRecords.length,
      byCategory: totalsByCategory(exposureRecords),
      byScope: totalsByScope(exposureRecords),
      byDisposition: totalsByDisposition(exposureRecords),
    },
    resources,
    declaration: {
      entryCount: declaration.entries.length,
      publicResourceCount: [...resourceByName.values()].filter((resource) => resource.scope === "public").length,
      internalResourceCount: [...resourceByName.values()].filter((resource) => resource.scope === "internal").length,
      unmatchedEntries: declaration.unmatchedEntries,
    },
    publicOutput: {
      root: publicOut,
      resourceCount: copyResult.resources.length,
      totalBytes: copyResult.totalBytes,
      resources: [...copyResult.resources].sort((left, right) => left.localeCompare(right)),
      readOnly: true,
    },
    metrics,
    checks,
    release: { allowed: false, reasons: [] },
    artifacts: {
      segments: "segments.ndjson",
      exposures: "exposures.ndjson",
      ownerTasks: "owner-tasks.md",
      publicManifest: "public-manifest.json",
    },
  };

  const elapsedMs = Number(process.hrtime.bigint() - startedAt) / 1_000_000;
  const selectedBudget = original.totalBytes <= 12 * 1024 * 1024 ? "12MiB" : "48MiB";
  const budget =
    selectedBudget === "12MiB"
      ? { maxBytes: 12 * 1024 * 1024, minThroughputMiBps: 18, maxPeakRssMiB: 192 }
      : { maxBytes: 48 * 1024 * 1024, minThroughputMiBps: 10, maxPeakRssMiB: 384 };
  const throughputMiBps = original.totalBytes / (1024 * 1024) / Math.max(elapsedMs / 1000, 0.000001);
  const peakRssMiB = process.resourceUsage().maxRSS / 1024;
  const performanceChecks: AuditCheck[] = [
    makeCheck("budget-size", original.totalBytes <= budget.maxBytes, `<= ${budget.maxBytes}`, original.totalBytes, `Selected ${selectedBudget} budget.`),
    makeCheck("budget-throughput", throughputMiBps >= budget.minThroughputMiBps, `>= ${budget.minThroughputMiBps}`, throughputMiBps, "Measured from audit start through convergence and final verification."),
    makeCheck("budget-peak-rss", peakRssMiB <= budget.maxPeakRssMiB, `<= ${budget.maxPeakRssMiB}`, peakRssMiB, "Linux process maxRSS."),
    makeCheck("intermediate-record-cap", metrics.intermediatePeakSegmentRecords <= metrics.resourceCount * 2, `<= ${metrics.resourceCount * 2}`, metrics.intermediatePeakSegmentRecords, "Bounded batches are flushed before the next segment is retained."),
  ];
  const performance: PerformanceReport = {
    totalBytes: original.totalBytes,
    elapsedMs,
    throughputMiBps,
    peakRssMiB,
    chunkSize,
    intermediatePeakSegmentRecords: metrics.intermediatePeakSegmentRecords,
    selectedBudget,
    budget,
    checks: performanceChecks,
  };
  report.checks.push(...performanceChecks);
  report.release.reasons = report.checks
    .filter((check) => !check.ok)
    .map((check) => `${check.name}: expected ${String(check.expected)}, got ${String(check.actual)}`);
  report.release.allowed = report.release.reasons.length === 0;

  await writeJson(performancePath, performance);
  await writeJson(reportPath, report);
  return { report, performance, segmentsPath, exposuresPath };
}
