import { spawnSync } from "node:child_process";
import { copyFile, mkdir, readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { readJson } from "./lib/report.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const ARTIFACTS = path.join(ROOT, "artifacts");
const REPORT_PATH = path.join(ARTIFACTS, "public-surface-report.json");
const BROWSER_PATH = path.join(ARTIFACTS, "browser-verification.json");

function runCommand(command, args = []) {
  const started = performance.now();
  const result = spawnSync(command, args, {
    cwd: ROOT,
    encoding: "utf8",
    env: process.env,
    maxBuffer: 20 * 1024 * 1024,
  });
  const durationMs = Math.round(performance.now() - started);
  if (result.status !== 0) {
    throw new Error(
      `${command} ${args.join(" ")} 失败（${result.status}）\nstdout:\n${result.stdout}\nstderr:\n${result.stderr}`,
    );
  }
  return { durationMs, stdout: result.stdout.trim(), stderr: result.stderr.trim() };
}

function runNode(script, args = []) {
  return runCommand(process.execPath, [path.join(ROOT, "scripts", script), ...args]);
}

function parseLastJsonLine(text) {
  const lines = text.split(/\r?\n/).filter(Boolean);
  for (let index = lines.length - 1; index >= 0; index -= 1) {
    try {
      return JSON.parse(lines[index]);
    } catch {
      // npm-style wrappers can emit prose before the machine-readable final line.
    }
  }
  return null;
}

function evidenceChecks(report, pageCount) {
  const pagePaths = new Set(
    report.resources
      .filter((resource) => resource.path.endsWith(".html") && resource.publicResource)
      .map((resource) => resource.path),
  );
  const sharedCss = report.resources.find((resource) => resource.path === "/assets/shared.css");
  const sharedJs = report.resources.find((resource) => resource.path === "/assets/device-console.js");
  const zeroReference = report.resources.find((resource) => resource.path === "/assets/zero-reference.css");
  const sourceMaps = report.resources.filter((resource) => resource.path.endsWith(".map"));
  const sanitizeResources = report.resources.filter((resource) => resource.decision === "sanitize");
  const internalPreviewScript = report.resources.find(
    (resource) => resource.path === "/assets/internal-preview.js",
  );
  const inlineInternalPages = new Set(
    report.resources
      .filter(
        (resource) =>
          resource.path.endsWith(".html") &&
          resource.exposureCategories.includes("inline-internal-address"),
      )
      .map((resource) => resource.path),
  );
  const inlineAndExternalPages = (internalPreviewScript?.directlyReferencedBy ?? []).filter(
    (pagePath) => inlineInternalPages.has(pagePath),
  );

  const checks = {
    pageCountMatches:
      pagePaths.size === pageCount && report.build.pageCount === pageCount && pageCount >= 80 && pageCount <= 200,
    everySanitizeHasExposure: sanitizeResources.every(
      (resource) => resource.exposureCategories.length > 0,
    ),
    sourcePageRelationsConsistent: report.resources.every(
      (resource) =>
        resource.directlyReferencedBy.every((pagePath) => resource.referencedBy.includes(pagePath)) &&
        resource.sourcePages.every(
          (pagePath) => pagePath === resource.path || resource.referencedBy.includes(pagePath),
        ),
    ),
    sharedStyleSourcesComplete:
      Boolean(sharedCss) &&
      sharedCss.referencedBy.length === pageCount &&
      [...pagePaths].every((pagePath) => sharedCss.referencedBy.includes(pagePath)),
    sharedScriptSourcesComplete:
      Boolean(sharedJs) &&
      sharedJs.referencedBy.length === pageCount &&
      [...pagePaths].every((pagePath) => sharedJs.referencedBy.includes(pagePath)),
    debugMapsAreSourceMapFormat:
      sourceMaps.length >= 1 &&
      sourceMaps.every(
        (resource) =>
          resource.exposureCategories.includes("debug-map") && resource.sourceMap?.valid === true,
      ),
    debugMapSourcesComplete: sourceMaps.every(
      (resource) =>
        resource.referencedBy.length === pageCount &&
        [...pagePaths].every((pagePath) => resource.referencedBy.includes(pagePath)),
    ),
    mapsFoundOnlyThroughDeclarations: sourceMaps.every((resource) =>
      resource.foundVia.includes("source-mapping-declaration"),
    ),
    zeroReferenceCaptured:
      Boolean(zeroReference) &&
      zeroReference.referencedBy.length === 0 &&
      zeroReference.decision === "sanitize",
    inlineAndExternalSameAddressCaseCaptured:
      Boolean(internalPreviewScript) && inlineAndExternalPages.length > 0,
    publicSurfaceHitCountsZero:
      report.verification.mapProbePass === true &&
      report.verification.internalAddressPass === true &&
      report.verification.publicSourceMapHits === 0 &&
      report.verification.publicInternalAddressHits === 0,
    publicSizesWithinLimits: report.verification.sizePass === true,
    classificationAuditPass:
      report.verification.classificationAudit?.pass === true &&
      report.verification.classificationAudit.sanitizeExposureCoverage >= 0.95 &&
      report.verification.classificationAudit.sourcePageCoverage >= 0.95,
  };
  return checks;
}

async function runScale(pageCount) {
  const build = runNode("build.mjs", ["--pages", String(pageCount)]);
  const publish = runNode("publish.mjs");
  const verify = runNode("verify-browser.mjs");
  const report = await readJson(REPORT_PATH);
  const browser = await readJson(BROWSER_PATH);
  const evidence = evidenceChecks(report, pageCount);
  const buildOutput = parseLastJsonLine(build.stdout);
  const publishOutput = parseLastJsonLine(publish.stdout);
  const browserOutput = parseLastJsonLine(verify.stdout);

  await copyFile(REPORT_PATH, path.join(ARTIFACTS, `scale-${pageCount}-public-surface-report.json`));
  await copyFile(BROWSER_PATH, path.join(ARTIFACTS, `scale-${pageCount}-browser-verification.json`));

  const passed =
    buildOutput?.pageCount === pageCount &&
    report.verification.pass === true &&
    report.metrics.pass === true &&
    browser.pass === true &&
    browser.totals.mismatchCount === 0 &&
    browser.totals.linkFailures === 0 &&
    browser.totals.hiddenSemanticElements === 0 &&
    browser.totals.pageErrors === 0 &&
    browser.totals.mapRequests === 0 &&
    Object.values(evidence).every(Boolean);

  return {
    pageCount,
    passed,
    buildDurationMs: build.durationMs,
    publishCommandDurationMs: publish.durationMs,
    browserVerificationCommandDurationMs: verify.durationMs,
    processingDurationMs: report.metrics.processingDurationMs,
    averageProcessingMsPerPage: Math.round((report.metrics.processingDurationMs / pageCount) * 1000) / 1000,
    peakRssMiB: report.metrics.peakRssMiB,
    tierA: report.metrics.tierA.pass,
    tierB: report.metrics.tierB.pass,
    publishOutput,
    browserOutput,
    pageSizes: {
      min: report.verification.publicPageMinBytes,
      max: report.verification.publicPageMaxBytes,
      total: report.verification.publicTotalBytes,
    },
    resourceSummary: report.summary,
    verification: report.verification,
    browserTotals: browser.totals,
    evidence,
  };
}

async function main() {
  await mkdir(ARTIFACTS, { recursive: true });
  const startedAt = new Date().toISOString();
  const unit = runCommand("npm", ["run", "test:unit"]);
  const scales = [];
  for (const pageCount of [80, 200]) {
    scales.push(await runScale(pageCount));
  }

  const scale80 = scales.find((scale) => scale.pageCount === 80);
  const scale200 = scales.find((scale) => scale.pageCount === 200);
  const averageTimeRatio =
    scale200.averageProcessingMsPerPage / scale80.averageProcessingMsPerPage;
  const scaling = {
    averageMsPerPageAt80: scale80.averageProcessingMsPerPage,
    averageMsPerPageAt200: scale200.averageProcessingMsPerPage,
    ratio: Math.round(averageTimeRatio * 1000) / 1000,
    limit: 1.5,
    pass: averageTimeRatio <= 1.5,
  };

  const report = {
    schemaVersion: 1,
    startedAt,
    finishedAt: new Date().toISOString(),
    unitTests: { passed: true, durationMs: unit.durationMs },
    scales,
    scaling,
    pass: scales.every((scale) => scale.passed) && scaling.pass,
  };
  await writeFile(
    path.join(ARTIFACTS, "acceptance-report.json"),
    `${JSON.stringify(report, null, 2)}\n`,
    "utf8",
  );
  console.log(
    JSON.stringify({
      pass: report.pass,
      scales: scales.map((scale) => ({
        pageCount: scale.pageCount,
        passed: scale.passed,
        processingDurationMs: scale.processingDurationMs,
        averageProcessingMsPerPage: scale.averageProcessingMsPerPage,
        peakRssMiB: scale.peakRssMiB,
        sourceMapHits: scale.verification.publicSourceMapHits,
        internalAddressHits: scale.verification.publicInternalAddressHits,
        browserMismatches: scale.browserTotals.mismatchCount,
      })),
      scaling,
    }),
  );
  if (!report.pass) {
    process.exitCode = 1;
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
