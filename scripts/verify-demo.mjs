import fs from "node:fs/promises";
import path from "node:path";
import { spawn } from "node:child_process";
import { scanTree } from "../dist/scanner.js";

const ROOT = path.resolve(".");
const DEMO = path.join(ROOT, ".work/demo");
const ARTIFACTS = path.join(ROOT, "artifacts");

function runNode(args) {
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, args, {
      cwd: ROOT,
      stdio: ["ignore", "pipe", "pipe"],
    });
    let stdout = "";
    let stderr = "";
    child.stdout.setEncoding("utf8");
    child.stderr.setEncoding("utf8");
    child.stdout.on("data", (chunk) => {
      stdout += chunk;
    });
    child.stderr.on("data", (chunk) => {
      stderr += chunk;
    });
    child.on("error", reject);
    child.on("close", (code) => resolve({ code, stdout, stderr }));
  });
}

async function readJson(file) {
  return JSON.parse(await fs.readFile(file, "utf8"));
}

async function readNdjson(file) {
  const text = await fs.readFile(file, "utf8");
  return text
    .split("\n")
    .filter((line) => line.trim())
    .map((line) => JSON.parse(line));
}

function fail(checks, name, detail, expected, actual) {
  checks.push({ name, ok: false, detail, expected, actual });
}

function pass(checks, name, detail, actual) {
  checks.push({ name, ok: true, detail, actual });
}

async function verifyVariant(label, compareChunks) {
  const variantRoot = path.join(DEMO, label);
  const host = path.join(variantRoot, "host");
  const out = path.join(ARTIFACTS, `audit-${label}`);
  const publicOut = path.join(ARTIFACTS, `public-${label}`);
  const compareFile = path.join(ARTIFACTS, `compare-${label}.json`);
  const checks = [];

  const compareRun = await runNode([
    "dist/cli.js",
    "compare",
    "--host",
    host,
    "--chunk-sizes",
    compareChunks,
    "--out",
    compareFile,
  ]);
  if (compareRun.code !== 0) {
    fail(checks, "segmentation-invariant", compareRun.stderr || compareRun.stdout, 0, "command-failed");
  }
  const comparison = await readJson(compareFile);
  if (comparison.differenceCount === 0) {
    pass(checks, "segmentation-invariant", "whole-file and segmented records are identical", 0);
  } else {
    fail(checks, "segmentation-invariant", "record differences exist", 0, comparison.differenceCount);
  }

  const auditRun = await runNode([
    "dist/cli.js",
    "audit",
    "--host",
    host,
    "--declaration",
    path.join(variantRoot, "public-scope.txt"),
    "--owners",
    path.join(variantRoot, "owners.json"),
    "--out",
    out,
    "--public-out",
    publicOut,
    "--chunk-size",
    "262144",
  ]);
  const report = await readJson(path.join(out, "report.json"));
  const performance = await readJson(path.join(out, "performance.json"));
  const exposures = await readNdjson(path.join(out, "exposures.ndjson"));
  const segments = await readNdjson(path.join(out, "segments.ndjson"));

  if (auditRun.code === 0 && report.release.allowed) {
    pass(checks, "release-allowed", "all artifact and resource budgets pass", true);
  } else {
    fail(
      checks,
      "release-allowed",
      auditRun.stderr || JSON.stringify(report.release.reasons),
      true,
      report.release.allowed,
    );
  }
  const expectedSize = label === "12miB" ? 12 * 1024 * 1024 : 48 * 1024 * 1024;
  const expectedBudget = label === "12miB" ? "12MiB" : "48MiB";
  const throughputFloor = label === "12miB" ? 18 : 10;
  const rssCeiling = label === "12miB" ? 192 : 384;
  if (report.totals.totalBytes === expectedSize) {
    pass(checks, "fixture-size", "fixture is exact", expectedSize);
  } else {
    fail(checks, "fixture-size", "fixture size mismatch", expectedSize, report.totals.totalBytes);
  }
  if (performance.selectedBudget === expectedBudget) {
    pass(checks, "budget-selection", "correct budget selected", expectedBudget);
  } else {
    fail(checks, "budget-selection", "wrong budget selected", expectedBudget, performance.selectedBudget);
  }
  if (performance.throughputMiBps >= throughputFloor) {
    pass(checks, "throughput", "throughput floor met", performance.throughputMiBps);
  } else {
    fail(checks, "throughput", "throughput below floor", `>= ${throughputFloor}`, performance.throughputMiBps);
  }
  if (performance.peakRssMiB <= rssCeiling) {
    pass(checks, "peak-rss", "RSS ceiling met", performance.peakRssMiB);
  } else {
    fail(checks, "peak-rss", "RSS above ceiling", `<= ${rssCeiling}`, performance.peakRssMiB);
  }
  if (performance.intermediatePeakSegmentRecords <= report.totals.resourceCount * 2) {
    pass(
      checks,
      "intermediate-record-cap",
      "streamed segment buffer stays within 2x resource count",
      performance.intermediatePeakSegmentRecords,
    );
  } else {
    fail(
      checks,
      "intermediate-record-cap",
      "too many buffered segments",
      `<= ${report.totals.resourceCount * 2}`,
      performance.intermediatePeakSegmentRecords,
    );
  }

  const requiredZeroMetrics = [
    "finalExposureCount",
    "debugMapsAvailable",
    "reconstructableSourceResources",
    "internalPathOrPreviewResources",
    "duplicateMergedRecords",
    "resolvedButStillAvailable",
    "undeclaredExposureWithoutReview",
    "publicOriginalSymmetricDifference",
    "resourceSummaryExposureMismatches",
    "segmentExposureReferenceMismatches",
    "duplicateSegmentExposureRefs",
  ];
  for (const metric of requiredZeroMetrics) {
    if (report.metrics[metric] === 0) {
      pass(checks, metric, "zero required", 0);
    } else {
      fail(checks, metric, "non-zero required metric", 0, report.metrics[metric]);
    }
  }
  if (report.metrics.publicOriginalMisclassificationRatio <= 0.03) {
    pass(
      checks,
      "public-original-misclassification",
      "within 3 percent",
      report.metrics.publicOriginalMisclassificationRatio,
    );
  } else {
    fail(
      checks,
      "public-original-misclassification",
      "above 3 percent",
      "<= 0.03",
      report.metrics.publicOriginalMisclassificationRatio,
    );
  }
  if (report.metrics.segmentCoverageComplete) {
    pass(checks, "segment-coverage", "all bytes covered", true);
  } else {
    fail(checks, "segment-coverage", "coverage gap", true, false);
  }

  const duplicateIds = exposures.length - new Set(exposures.map((item) => item.id)).size;
  if (duplicateIds === 0) pass(checks, "unique-exposure-ids", "no duplicate merged records", 0);
  else fail(checks, "unique-exposure-ids", "duplicate merged records", 0, duplicateIds);

  const reviewMismatch = exposures.filter(
    (item) => item.scope === "undeclared" && item.disposition !== "review-required",
  ).length;
  if (reviewMismatch === 0) {
    pass(checks, "undeclared-review", "all undeclared exposures remain review-required", 0);
  } else {
    fail(checks, "undeclared-review", "undeclared exposure was silently released", 0, reviewMismatch);
  }

  const summaryMismatch = report.resources.filter((resource) => {
    const detail = exposures.filter((item) => item.resource === resource.resource);
    return detail.length !== resource.exposureCount;
  }).length;
  if (summaryMismatch === 0) {
    pass(checks, "resource-summary-detail", "per-resource totals equal detail", 0);
  } else {
    fail(checks, "resource-summary-detail", "summary/detail mismatch", 0, summaryMismatch);
  }

  const segmentsByResource = new Map();
  for (const segment of segments) {
    const group = segmentsByResource.get(segment.resource);
    if (group) group.push(segment);
    else segmentsByResource.set(segment.resource, [segment]);
  }
  let lookupMismatch = 0;
  for (const resource of report.resources) {
    const group = (segmentsByResource.get(resource.resource) ?? []).sort(
      (left, right) => left.byteStart - right.byteStart,
    );
    if (group.length !== resource.segmentCount) lookupMismatch += 1;
    if (group[0]?.byteStart !== 0 || group.at(-1)?.byteEnd !== resource.size) lookupMismatch += 1;
    for (let index = 1; index < group.length; index += 1) {
      if (group[index].byteStart !== group[index - 1].byteEnd) lookupMismatch += 1;
    }
  }
  if (lookupMismatch === 0) {
    pass(checks, "segment-lookup", "every resource is fully and contiguously addressable", 0);
  } else {
    fail(checks, "segment-lookup", "segment lookup mismatch", 0, lookupMismatch);
  }

  const targetPage = "pages/doc-071.html";
  const queryRun = await runNode([
    "dist/cli.js",
    "query",
    "--report",
    out,
    "--resource",
    targetPage,
  ]);
  let query = null;
  try {
    query = JSON.parse(queryRun.stdout);
  } catch {
    query = null;
  }
  if (query && query.summary && query.exposures.length === query.summary.exposureCount) {
    const attributionOk = query.exposures.every(
      (item) => item.attribution.sourceResource === targetPage,
    );
    if (attributionOk) pass(checks, "resource-query", "query returns complete matching detail", targetPage);
    else fail(checks, "resource-query", "query attribution mismatch", targetPage, "other-resource");
  } else {
    fail(checks, "resource-query", "query did not return the resource", targetPage, query);
  }

  return {
    label,
    host,
    report,
    performance,
    checks,
    comparison: {
      ok: comparison.ok,
      differenceCount: comparison.differenceCount,
      modes: comparison.modes.map((mode) => ({
        mode: mode.mode,
        chunkSize: mode.chunkSize,
        segmentCount: mode.segmentCount,
        exposureCount: mode.exposureCount,
      })),
    },
  };
}

async function verifyNewReferenceAttribution() {
  const root = path.join(DEMO, "attribution-check");
  await fs.rm(root, { recursive: true, force: true });
  await fs.mkdir(path.join(root, "pages"), { recursive: true });
  await fs.copyFile(
    path.join(DEMO, "12miB/host/pages/doc-071.html"),
    path.join(root, "pages/doc-071.html"),
  );
  await fs.copyFile(
    path.join(DEMO, "12miB/host/pages/doc-072.html"),
    path.join(root, "pages/doc-072.html"),
  );
  const target = path.join(root, "pages/doc-071.html");
  await fs.chmod(target, 0o644);
  const original = await fs.readFile(target);
  const token = '__INTERNAL_CONFIG__/release/newly-added-config';
  const addition = Buffer.from(`\nconst addedInternalConfig="${token}";\n`);
  await fs.writeFile(target, Buffer.concat([original, addition]), { mode: 0o644 });
  const start = original.length + Buffer.byteLength('\nconst addedInternalConfig="');
  const result = await scanTree(root, { chunkSize: 4093, overlapBytes: 32768 });
  const record = result.exposures.find(
    (item) =>
      item.resource === "pages/doc-071.html" &&
      item.byteStart === start &&
      item.byteEnd === start + Buffer.byteLength(token),
  );
  return {
    name: "new-reference-attribution",
    ok: Boolean(record),
    expected: {
      resource: "pages/doc-071.html",
      byteStart: start,
      byteEnd: start + Buffer.byteLength(token),
      category: "internal-path",
    },
    actual: record
      ? {
          resource: record.resource,
          byteStart: record.byteStart,
          byteEnd: record.byteEnd,
          category: record.category,
        }
      : null,
  };
}

async function main() {
  await fs.mkdir(ARTIFACTS, { recursive: true });
  const buildRun = await runNode(["scripts/build-demo.mjs"]);
  if (buildRun.code !== 0) {
    throw new Error(`demo generation failed: ${buildRun.stderr || buildRun.stdout}`);
  }
  const variants = [];
  variants.push(await verifyVariant("12miB", "whole,65537,4093"));
  variants.push(await verifyVariant("48miB", "whole,131071,4093"));
  const attribution = await verifyNewReferenceAttribution();
  const allChecks = [
    ...variants.flatMap((variant) =>
      variant.checks.map((check) => ({ variant: variant.label, ...check })),
    ),
    attribution,
  ];
  const failures = allChecks.filter((check) => !check.ok);
  const summary = {
    ok: failures.length === 0,
    generatedFrom: "deterministic local fixtures",
    variants: variants.map((variant) => ({
      label: variant.label,
      totalBytes: variant.report.totals.totalBytes,
      resourceCount: variant.report.totals.resourceCount,
      exposureCount: variant.report.totals.exposureCount,
      finalExposureCount: variant.report.metrics.finalExposureCount,
      differences: variant.comparison.differenceCount,
      throughputMiBps: variant.performance.throughputMiBps,
      peakRssMiB: variant.performance.peakRssMiB,
      selectedBudget: variant.performance.selectedBudget,
      intermediatePeakSegmentRecords: variant.performance.intermediatePeakSegmentRecords,
      releaseAllowed: variant.report.release.allowed,
      checks: variant.checks,
    })),
    newReferenceAttribution: attribution,
    failureCount: failures.length,
    failures,
  };
  await fs.writeFile(
    path.join(ARTIFACTS, "verification-summary.json"),
    `${JSON.stringify(summary, null, 2)}\n`,
    "utf8",
  );
  process.stdout.write(
    `${JSON.stringify(
      {
        ok: summary.ok,
        variants: summary.variants.map((variant) => ({
          label: variant.label,
          totalBytes: variant.totalBytes,
          exposureCount: variant.exposureCount,
          differences: variant.differences,
          throughputMiBps: variant.throughputMiBps,
          peakRssMiB: variant.peakRssMiB,
          intermediatePeakSegmentRecords: variant.intermediatePeakSegmentRecords,
          releaseAllowed: variant.releaseAllowed,
        })),
        newReferenceAttribution: attribution,
        failureCount: summary.failureCount,
      },
      null,
      2,
    )}\n`,
  );
  if (!summary.ok) process.exitCode = 1;
}

main().catch((error) => {
  process.stderr.write(`${error instanceof Error ? error.stack : String(error)}\n`);
  process.exitCode = 1;
});
