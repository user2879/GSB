import fs from "node:fs/promises";
import path from "node:path";
import { createHash } from "node:crypto";
import type {
  DetectedExposure,
  LocatedExposure,
  ExposureCategory,
  RemediationAction,
  ResourceKind,
  ResourceSummary,
  ScanOptions,
  ScanTreeResult,
  SegmentRecord,
} from "./types.js";
import {
  DEFAULT_CHUNK_SIZE,
  DEFAULT_OVERLAP_BYTES,
  bestDeclarationEntry,
  classifyResourceKind,
  exposureId,
  normalizeResourcePath,
} from "./util.js";
import { detectExposures } from "./detect.js";
import { EMPTY_CATEGORY_COUNTS, EMPTY_DISPOSITION_COUNTS } from "./types.js";

interface WalkEntry {
  resource: string;
  absolutePath: string;
  size: number;
}

async function walkHost(root: string): Promise<WalkEntry[]> {
  const output: WalkEntry[] = [];

  async function visit(absoluteDirectory: string, relativeDirectory: string): Promise<void> {
    const entries = await fs.readdir(absoluteDirectory, { withFileTypes: true });
    entries.sort((left, right) => left.name.localeCompare(right.name));
    for (const entry of entries) {
      const absolutePath = path.join(absoluteDirectory, entry.name);
      const resource = relativeDirectory
        ? normalizeResourcePath(`${relativeDirectory}/${entry.name}`)
        : normalizeResourcePath(entry.name);
      if (entry.isSymbolicLink()) continue;
      if (entry.isDirectory()) {
        await visit(absolutePath, resource);
      } else if (entry.isFile()) {
        const info = await fs.stat(absolutePath);
        output.push({ resource, absolutePath, size: info.size });
      }
    }
  }

  await visit(path.resolve(root), "");
  output.sort((left, right) => left.resource.localeCompare(right.resource));
  return output;
}

function plannedAction(scope: "public" | "internal" | "undeclared", kind: ResourceKind, exposureCount: number): RemediationAction {
  if (scope === "undeclared") return "withhold";
  if (scope === "internal") return "remove";
  if (kind === "debug-map") return "remove";
  return exposureCount > 0 ? "sanitize" : "publish";
}

async function readExact(
  handle: fs.FileHandle,
  position: number,
  length: number,
): Promise<Buffer> {
  const buffer = Buffer.allocUnsafe(length);
  let offset = 0;
  while (offset < length) {
    const { bytesRead } = await handle.read(buffer, offset, length - offset, position + offset);
    if (bytesRead === 0) throw new Error(`Unexpected EOF while reading ${length} bytes at ${position}`);
    offset += bytesRead;
  }
  return buffer;
}

export async function scanTree(root: string, options: ScanOptions = {}): Promise<ScanTreeResult> {
  const resolvedRoot = path.resolve(root);
  const chunkSize = options.chunkSize ?? DEFAULT_CHUNK_SIZE;
  const overlapBytes = options.overlapBytes ?? DEFAULT_OVERLAP_BYTES;
  if (!Number.isSafeInteger(chunkSize) || chunkSize <= 0) {
    throw new Error(`chunkSize must be a positive integer, got ${chunkSize}`);
  }
  if (!Number.isSafeInteger(overlapBytes) || overlapBytes < 0) {
    throw new Error(`overlapBytes must be a non-negative integer, got ${overlapBytes}`);
  }

  const files = await walkHost(resolvedRoot);
  const selectedFiles = files
    .map((file) => ({ ...file, kind: classifyResourceKind(file.resource) }))
    .filter(
      (file) =>
        !options.includeResource || options.includeResource(file.resource, file.kind),
    );
  await options.onPlan?.({ resourceCount: selectedFiles.length });
  const resources: ResourceSummary[] = [];
  const exposures: LocatedExposure[] = [];
  let totalBytes = 0;
  let segmentCount = 0;
  let peakSegmentBufferRecords = 0;

  for (const file of selectedFiles) {
    const kind = file.kind;
    const declarationEntry = bestDeclarationEntry(file.resource, options.declaration);
    const scope = declarationEntry?.scope ?? "undeclared";
    const owner = declarationEntry?.owner ?? options.ownerMap?.get(file.resource) ?? null;
    const resourceExposures: LocatedExposure[] = [];
    const acceptedRanges: Array<{ byteStart: number; byteEnd: number }> = [];
    const seenExposureIds = new Set<string>();
    const byCategory = EMPTY_CATEGORY_COUNTS();
    let resourceSegmentCount = 0;
    let coverageComplete = true;
    let expectedSegmentStart = 0;
    const hash = createHash("sha256");

    const handle = await fs.open(file.absolutePath, "r");
    try {
      if (file.size === 0) {
        const segment: SegmentRecord = {
          resource: file.resource,
          segmentIndex: 0,
          byteStart: 0,
          byteEnd: 0,
          exposureIds: [],
        };
        resourceSegmentCount = 1;
        segmentCount += 1;
        peakSegmentBufferRecords = Math.max(peakSegmentBufferRecords, 1);
        await options.onSegment?.(segment);
      }

      for (let chunkStart = 0; chunkStart < file.size; chunkStart += chunkSize) {
        const chunkEnd = Math.min(file.size, chunkStart + chunkSize);
        const windowStart = Math.max(0, chunkStart - overlapBytes);
        const windowEnd = Math.min(file.size, chunkEnd + overlapBytes);
        const window = await readExact(handle, windowStart, windowEnd - windowStart);
        const chunkOffsetInWindow = chunkStart - windowStart;
        hash.update(window.subarray(chunkOffsetInWindow, chunkOffsetInWindow + chunkEnd - chunkStart));

        const detected = detectExposures(window, {
          resource: file.resource,
          resourceKind: kind,
          baseOffset: windowStart,
          fileSize: file.size,
          segmentStart: chunkStart,
          segmentEnd: chunkEnd,
        });

        const exposureIds: string[] = [];
        for (const item of detected) {
          const id = exposureId({ resource: file.resource, ...item });
          if (seenExposureIds.has(id)) continue;
          if (
            item.pattern !== "map-resource" &&
            acceptedRanges.some(
              (range) => item.byteStart < range.byteEnd && range.byteStart < item.byteEnd,
            )
          ) {
            continue;
          }
          if (item.pattern !== "map-resource") {
            acceptedRanges.push({ byteStart: item.byteStart, byteEnd: item.byteEnd });
          }
          seenExposureIds.add(id);
          resourceExposures.push({
            resource: file.resource,
            resourceKind: kind,
            segmentIndex: resourceSegmentCount,
            ...item,
          });
          exposureIds.push(id);
          byCategory[item.category] += 1;
        }

        if (chunkStart !== expectedSegmentStart) coverageComplete = false;
        expectedSegmentStart = chunkEnd;
        const segment: SegmentRecord = {
          resource: file.resource,
          segmentIndex: resourceSegmentCount,
          byteStart: chunkStart,
          byteEnd: chunkEnd,
          exposureIds,
        };
        resourceSegmentCount += 1;
        segmentCount += 1;
        peakSegmentBufferRecords = Math.max(peakSegmentBufferRecords, 1);
        await options.onSegment?.(segment);
      }
      if (expectedSegmentStart !== file.size) coverageComplete = false;
    } finally {
      await handle.close();
    }

    const merged = [...resourceExposures].sort(
      (left, right) =>
        left.byteStart - right.byteStart ||
        left.byteEnd - right.byteEnd ||
        left.category.localeCompare(right.category),
    );
    for (const item of merged) {
      exposures.push(item);
    }
    resourceExposures.length = 0;

    const action = plannedAction(scope, kind, merged.length);
    const byDisposition = EMPTY_DISPOSITION_COUNTS();
    if (scope === "undeclared") {
      byDisposition["review-required"] = merged.length;
    } else if (scope === "internal" || kind === "debug-map") {
      byDisposition.resolved = merged.length;
    } else {
      byDisposition.resolved = merged.length;
    }

    const summary: ResourceSummary = {
      resource: file.resource,
      size: file.size,
      sha256: hash.digest("hex"),
      kind,
      scope,
      owner,
      segmentCount: resourceSegmentCount,
      exposureCount: merged.length,
      byCategory,
      byDisposition,
      coverageComplete,
      publicAfter: scope === "public" && kind !== "debug-map",
      action,
    };
    resources.push(summary);
    totalBytes += file.size;
    await options.onMergedResource?.(summary);
  }

  return { resources, exposures, totalBytes, segmentCount, peakSegmentBufferRecords };
}

export function countExposureCategories(
  exposures: Iterable<Pick<DetectedExposure, "category">>,
): Record<ExposureCategory, number> {
  const counts = EMPTY_CATEGORY_COUNTS();
  for (const exposure of exposures) counts[exposure.category] += 1;
  return counts;
}
