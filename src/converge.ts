import fs from "node:fs/promises";
import path from "node:path";
import type {
  Declaration,
  ExposureRecord,
  LocatedExposure,
  RemediationAction,
  ResourceKind,
  ResourceSummary,
  ScanTreeResult,
} from "./types.js";
import { bestDeclarationEntry, exposureId, normalizeResourcePath } from "./util.js";

export interface OwnerMap {
  owners: ReadonlyMap<string, string>;
}

export async function loadOwnerMap(filePath: string | undefined): Promise<OwnerMap> {
  if (!filePath) return { owners: new Map() };
  const parsed = JSON.parse(await fs.readFile(filePath, "utf8")) as unknown;
  const owners = new Map<string, string>();
  if (typeof parsed !== "object" || parsed === null) return { owners };
  const record = parsed as Record<string, unknown>;
  const source = record.owners;
  if (typeof source === "object" && source !== null && !Array.isArray(source)) {
    for (const [resource, owner] of Object.entries(source as Record<string, unknown>)) {
      if (typeof owner === "string" && owner.trim()) {
        owners.set(normalizeResourcePath(resource), owner.trim());
      }
    }
  }
  if (Array.isArray(record.pages)) {
    for (const page of record.pages) {
      if (typeof page !== "object" || page === null) continue;
      const pageRecord = page as Record<string, unknown>;
      const resource = pageRecord.resource ?? pageRecord.path;
      const owner = pageRecord.owner;
      if (typeof resource === "string" && typeof owner === "string" && owner.trim()) {
        owners.set(normalizeResourcePath(resource), owner.trim());
      }
    }
  }
  return { owners };
}

export function actionForResource(
  scope: "public" | "internal" | "undeclared",
  kind: ResourceKind,
  exposureCount: number,
): RemediationAction {
  if (scope === "undeclared") return "withhold";
  if (scope === "internal") return "remove";
  if (kind === "debug-map") return "remove";
  return exposureCount > 0 ? "sanitize" : "publish";
}

export function exposureKey(exposure: {
  resource: string;
  category: string;
  byteStart: number;
  byteEnd: number;
}): string {
  return `${exposure.resource}\0${exposure.category}\0${exposure.byteStart}\0${exposure.byteEnd}`;
}

export function buildExposureRecords(
  exposures: LocatedExposure[],
  resources: ResourceSummary[],
  declaration: Declaration,
  owners: ReadonlyMap<string, string>,
  chunkSize: number,
  finalKeys: ReadonlySet<string>,
): ExposureRecord[] {
  const sizeByResource = new Map(resources.map((resource) => [resource.resource, resource.size]));
  return exposures.map((exposure) => {
    const declarationEntry = bestDeclarationEntry(exposure.resource, declaration);
    const scope = declarationEntry?.scope ?? "undeclared";
    const owner = declarationEntry?.owner ?? owners.get(exposure.resource) ?? null;
    const availableAfter = finalKeys.has(exposureKey(exposure));
    const action = actionForResource(scope, exposure.resourceKind, 1);
    const disposition =
      scope === "undeclared" ? "review-required" : availableAfter ? "open" : "resolved";
    const segmentByteStart = exposure.segmentIndex * chunkSize;
    const size = sizeByResource.get(exposure.resource) ?? 0;
    return {
      id: exposureId(exposure),
      resource: exposure.resource,
      resourceKind: exposure.resourceKind,
      byteStart: exposure.byteStart,
      byteEnd: exposure.byteEnd,
      redactionByteStart: exposure.redactionByteStart,
      redactionByteEnd: exposure.redactionByteEnd,
      category: exposure.category,
      pattern: exposure.pattern,
      value: exposure.value,
      scope,
      owner,
      disposition,
      availableAfter,
      action,
      attribution: {
        sourceResource: exposure.resource,
        sourceByteStart: exposure.byteStart,
        sourceByteEnd: exposure.byteEnd,
      },
      segment: {
        index: exposure.segmentIndex,
        byteStart: Math.min(segmentByteStart, size),
        byteEnd: Math.min(size, segmentByteStart + chunkSize),
      },
    };
  });
}

function mergeRanges(ranges: Array<{ start: number; end: number }>): Array<{ start: number; end: number }> {
  const sorted = ranges
    .filter((range) => range.end > range.start)
    .sort((left, right) => left.start - right.start || left.end - right.end);
  const merged: Array<{ start: number; end: number }> = [];
  for (const range of sorted) {
    const last = merged.at(-1);
    if (!last || range.start > last.end) merged.push({ ...range });
    else last.end = Math.max(last.end, range.end);
  }
  return merged;
}

async function copySanitized(
  source: string,
  destination: string,
  size: number,
  ranges: Array<{ start: number; end: number }>,
  copyChunkSize = 256 * 1024,
): Promise<void> {
  const merged = mergeRanges(ranges);
  if (merged.length === 0) {
    await fs.copyFile(source, destination);
    return;
  }
  const input = await fs.open(source, "r");
  const output = await fs.open(destination, "w", 0o444);
  try {
    let position = 0;
    while (position < size) {
      const length = Math.min(copyChunkSize, size - position);
      const buffer = Buffer.allocUnsafe(length);
      let offset = 0;
      while (offset < length) {
        const { bytesRead } = await input.read(buffer, offset, length - offset, position + offset);
        if (bytesRead === 0) throw new Error(`Unexpected EOF sanitizing ${source}`);
        offset += bytesRead;
      }
      for (const range of merged) {
        if (range.end <= position) continue;
        if (range.start >= position + length) break;
        buffer.fill(0x78, Math.max(0, range.start - position), Math.min(length, range.end - position));
      }
      let written = 0;
      while (written < length) {
        const { bytesWritten } = await output.write(buffer, written, length - written);
        written += bytesWritten;
      }
      position += length;
    }
  } finally {
    await input.close();
    await output.close();
  }
}

export interface PublicCopyResult {
  root: string;
  resources: string[];
  totalBytes: number;
  skippedPublicDebugMaps: string[];
}

export async function buildConvergedPublicTree(
  hostRoot: string,
  publicRoot: string,
  resources: ResourceSummary[],
  exposures: LocatedExposure[],
): Promise<PublicCopyResult> {
  await fs.rm(publicRoot, { recursive: true, force: true, maxRetries: 3 });
  await fs.mkdir(publicRoot, { recursive: true, mode: 0o755 });
  const exposuresByResource = new Map<string, LocatedExposure[]>();
  for (const exposure of exposures) {
    const group = exposuresByResource.get(exposure.resource);
    if (group) group.push(exposure);
    else exposuresByResource.set(exposure.resource, [exposure]);
  }

  const copied: string[] = [];
  const skippedPublicDebugMaps: string[] = [];
  const publicResources = [...resources]
    .filter((resource) => resource.scope === "public")
    .sort((left, right) => left.resource.localeCompare(right.resource));
  for (const resource of publicResources) {
    if (resource.kind === "debug-map") skippedPublicDebugMaps.push(resource.resource);
  }
  let nextResource = 0;
  const workerCount = Math.min(16, publicResources.filter((resource) => resource.kind !== "debug-map").length);
  await Promise.all(
    Array.from({ length: workerCount }, async () => {
      while (true) {
        const index = nextResource;
        nextResource += 1;
        const resource = publicResources[index];
        if (!resource) return;
        if (resource.kind === "debug-map") continue;
        const source = path.join(hostRoot, ...resource.resource.split("/"));
        const destination = path.join(publicRoot, ...resource.resource.split("/"));
        await fs.mkdir(path.dirname(destination), { recursive: true, mode: 0o755 });
        const ranges = (exposuresByResource.get(resource.resource) ?? []).map((exposure) => ({
          start: exposure.redactionByteStart,
          end: exposure.redactionByteEnd,
        }));
        await copySanitized(source, destination, resource.size, ranges);
        copied.push(resource.resource);
      }
    }),
  );
  copied.sort((left, right) => left.localeCompare(right));
  const totalBytes = publicResources
    .filter((resource) => resource.kind !== "debug-map")
    .reduce((sum, resource) => sum + resource.size, 0);

  await makeTreeReadOnly(publicRoot);
  return {
    root: publicRoot,
    resources: copied,
    totalBytes,
    skippedPublicDebugMaps: skippedPublicDebugMaps.sort((left, right) => left.localeCompare(right)),
  };
}

async function makeTreeReadOnly(root: string): Promise<void> {
  async function visit(directory: string): Promise<void> {
    const entries = await fs.readdir(directory, { withFileTypes: true });
    await Promise.all(
      entries.map(async (entry) => {
        const absolute = path.join(directory, entry.name);
        if (entry.isDirectory()) {
          await visit(absolute);
          await fs.chmod(absolute, 0o555);
        } else if (entry.isFile()) {
          await fs.chmod(absolute, 0o444);
        }
      }),
    );
  }
  await visit(root);
  await fs.chmod(root, 0o555);
}

export async function makeTreeWritable(root: string): Promise<void> {
  try {
    const info = await fs.stat(root);
    if (!info.isDirectory()) return;
  } catch {
    return;
  }
  async function visit(directory: string): Promise<void> {
    await fs.chmod(directory, 0o755).catch(() => undefined);
    const entries = await fs.readdir(directory, { withFileTypes: true }).catch(() => []);
    await Promise.all(
      entries.map(async (entry) => {
        const absolute = path.join(directory, entry.name);
        if (entry.isDirectory()) await visit(absolute);
        else if (entry.isFile()) await fs.chmod(absolute, 0o644).catch(() => undefined);
      }),
    );
  }
  await visit(root);
}

export function publicAvailabilityMetrics(
  finalScan: ScanTreeResult,
  expectedPublicResources: ReadonlySet<string>,
  copiedPublicResources: ReadonlySet<string>,
): {
  debugMapsAvailable: number;
  reconstructableSourceResources: number;
  internalPathOrPreviewResources: number;
  publicOriginalSymmetricDifference: number;
} {
  const debugMapsAvailable = finalScan.resources.filter((resource) => resource.kind === "debug-map").length;
  const reconstructableSourceResources = finalScan.resources.filter(
    (resource) => resource.byCategory["source-content"] > 0 || resource.kind === "debug-map",
  ).length;
  const internalPathOrPreviewResources = finalScan.resources.filter(
    (resource) => resource.byCategory["internal-path"] > 0 || resource.byCategory["internal-preview"] > 0,
  ).length;
  let symmetricDifference = 0;
  for (const resource of expectedPublicResources) {
    if (!copiedPublicResources.has(resource)) symmetricDifference += 1;
  }
  for (const resource of copiedPublicResources) {
    if (!expectedPublicResources.has(resource)) symmetricDifference += 1;
  }
  return {
    debugMapsAvailable,
    reconstructableSourceResources,
    internalPathOrPreviewResources,
    publicOriginalSymmetricDifference: symmetricDifference,
  };
}

export function writeOwnerTasksMarkdown(
  resources: ResourceSummary[],
  exposures: ExposureRecord[],
): string {
  const declared = exposures.filter((exposure) => exposure.scope !== "undeclared");
  const undeclared = exposures.filter((exposure) => exposure.scope === "undeclared");
  const grouped = new Map<string, ExposureRecord[]>();
  for (const exposure of exposures) {
    const owner = exposure.owner ?? "unassigned";
    const group = grouped.get(owner);
    if (group) group.push(exposure);
    else grouped.set(owner, [exposure]);
  }

  const summaryByResource = new Map(resources.map((resource) => [resource.resource, resource]));
  const lines: string[] = [
    "# Exposure remediation tasks",
    "",
    "This file is deterministic for a fixed hosted tree and declaration. Byte ranges are file-local and end-exclusive.",
    "",
    "## Scope summary",
    "",
    `- Declared entries with exposures: ${declared.length}`,
    `- Review-required entries outside the declaration: ${undeclared.length}`,
    `- Resources in ledger: ${resources.length}`,
    "",
    "## Review required (outside declaration)",
    "",
  ];

  if (undeclared.length === 0) {
    lines.push("- None.", "");
  } else {
    for (const exposure of undeclared) {
      lines.push(
        `- [ ] \`${exposure.resource}\` bytes [${exposure.byteStart}, ${exposure.byteEnd}) ` +
          `${exposure.category}/${exposure.pattern}; owner=${exposure.owner ?? "unassigned"}; ` +
          `status=${exposure.disposition}; scope=${exposure.scope}`,
      );
    }
    lines.push("");
  }

  lines.push("## Declared remediation by owner", "");
  for (const owner of [...grouped.keys()].sort((left, right) => left.localeCompare(right))) {
    const items = grouped.get(owner)!;
    const unresolved = items.filter((item) => item.disposition !== "resolved").length;
    lines.push(`### ${owner}`, "");
    lines.push(
      `- Task count: ${items.length}; unresolved/open/review: ${unresolved}`,
      "",
    );
    const byResource = new Map<string, ExposureRecord[]>();
    for (const item of items) {
      const group = byResource.get(item.resource);
      if (group) group.push(item);
      else byResource.set(item.resource, [item]);
    }
    for (const resource of [...byResource.keys()].sort((left, right) => left.localeCompare(right))) {
      const resourceExposures = byResource.get(resource)!;
      const summary = summaryByResource.get(resource);
      const action = resourceExposures[0]?.action ?? summary?.action ?? "publish";
      const scope = resourceExposures[0]?.scope ?? summary?.scope ?? "undeclared";
      const statusCounts = new Map<string, number>();
      for (const item of resourceExposures) {
        statusCounts.set(item.disposition, (statusCounts.get(item.disposition) ?? 0) + 1);
      }
      const statuses = [...statusCounts.entries()]
        .sort(([left], [right]) => left.localeCompare(right))
        .map(([status, count]) => `${status}=${count}`)
        .join(", ");
      lines.push(
        `- \`${resource}\` scope=${scope}; action=${action}; exposures=${resourceExposures.length}; ${statuses}`,
      );
      for (const item of resourceExposures.sort(
        (left, right) => left.byteStart - right.byteStart || left.category.localeCompare(right.category),
      )) {
        lines.push(
          `  - bytes [${item.byteStart}, ${item.byteEnd}) ${item.category}/${item.pattern}; ` +
            `status=${item.disposition}; source=${item.attribution.sourceResource}`,
        );
      }
    }
    lines.push("");
  }

  return `${lines.join("\n").trimEnd()}\n`;
}
