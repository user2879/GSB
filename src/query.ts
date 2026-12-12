import fs from "node:fs/promises";
import path from "node:path";
import readline from "node:readline";
import type { AuditReport, ExposureRecord, SegmentRecord } from "./types.js";

async function forEachNdjsonLine<T>(filePath: string, visit: (record: T) => void): Promise<void> {
  const stream = await fs.open(filePath, "r");
  try {
    const lines = readline.createInterface({ input: stream.createReadStream(), crlfDelay: Infinity });
    for await (const line of lines) {
      if (!line.trim()) continue;
      visit(JSON.parse(line) as T);
    }
  } finally {
    await stream.close();
  }
}

export async function queryResource(
  reportDirectoryOrFile: string,
  resource: string,
): Promise<{
  resource: string;
  summary: AuditReport["resources"][number] | null;
  segments: SegmentRecord[];
  exposures: ExposureRecord[];
}> {
  const resolved = path.resolve(reportDirectoryOrFile);
  const stat = await fs.stat(resolved);
  const reportDirectory = stat.isDirectory() ? resolved : path.dirname(resolved);
  const reportPath = stat.isDirectory() ? path.join(resolved, "report.json") : resolved;
  const report = JSON.parse(await fs.readFile(reportPath, "utf8")) as AuditReport;
  const segments: SegmentRecord[] = [];
  const exposures: ExposureRecord[] = [];
  await forEachNdjsonLine<SegmentRecord>(path.join(reportDirectory, report.artifacts.segments), (record) => {
    if (record.resource === resource) segments.push(record);
  });
  await forEachNdjsonLine<ExposureRecord>(path.join(reportDirectory, report.artifacts.exposures), (record) => {
    if (record.resource === resource) exposures.push(record);
  });
  segments.sort((left, right) => left.segmentIndex - right.segmentIndex);
  exposures.sort(
    (left, right) =>
      left.byteStart - right.byteStart ||
      left.byteEnd - right.byteEnd ||
      left.category.localeCompare(right.category),
  );
  return {
    resource,
    summary: report.resources.find((item) => item.resource === resource) ?? null,
    segments,
    exposures,
  };
}
