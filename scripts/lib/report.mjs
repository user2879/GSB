import { readFile } from "node:fs/promises";

export const OBTAINABLE_CATEGORIES = new Set([
  "debug-map",
  "source-recoverable",
  "inline-internal-address",
  "internal-resource-reference",
  "embedded-internal-address",
  "internal-preview",
  "unscoped-resource",
]);

export async function readJson(filePath, fallback = undefined) {
  try {
    return JSON.parse(await readFile(filePath, "utf8"));
  } catch (error) {
    if (error?.code === "ENOENT" && fallback !== undefined) {
      return fallback;
    }
    throw error;
  }
}

export function isObtainable(resource) {
  return (resource?.exposureCategories ?? []).some((category) =>
    OBTAINABLE_CATEGORIES.has(category),
  );
}

export function createReportDiff(previousReport, currentReport) {
  const previous = new Map(
    (previousReport?.resources ?? []).map((resource) => [resource.path, resource]),
  );
  const current = new Map(
    (currentReport?.resources ?? []).map((resource) => [resource.path, resource]),
  );

  const addedObtainableResources = [];
  const sanitizeToRelease = [];
  const releaseToSanitize = [];
  const removedResources = [];

  for (const [resourcePath, resource] of current) {
    const before = previous.get(resourcePath);
    if (isObtainable(resource) && (!before || !isObtainable(before))) {
      addedObtainableResources.push({
        path: resourcePath,
        exposureCategories: resource.exposureCategories,
        decision: resource.decision,
      });
    }
    if (before && before.decision === "sanitize" && resource.decision === "release") {
      sanitizeToRelease.push({
        path: resourcePath,
        previousDecision: before.decision,
        currentDecision: resource.decision,
      });
    }
    if (before && before.decision === "release" && resource.decision === "sanitize") {
      releaseToSanitize.push({
        path: resourcePath,
        previousDecision: before.decision,
        currentDecision: resource.decision,
      });
    }
  }

  for (const [resourcePath, resource] of previous) {
    if (!current.has(resourcePath)) {
      removedResources.push({ path: resourcePath, previousDecision: resource.decision });
    }
  }

  const byPath = (left, right) => left.path.localeCompare(right.path, "en");
  addedObtainableResources.sort(byPath);
  sanitizeToRelease.sort(byPath);
  releaseToSanitize.sort(byPath);
  removedResources.sort(byPath);

  return {
    comparedAt: new Date().toISOString(),
    baseline: previousReport
      ? {
          generatedAt: previousReport.generatedAt ?? null,
          release: previousReport.scope?.release ?? null,
          resourceCount: previousReport.resources?.length ?? 0,
        }
      : null,
    current: {
      generatedAt: currentReport.generatedAt ?? null,
      release: currentReport.scope?.release ?? null,
      resourceCount: currentReport.resources?.length ?? 0,
    },
    summary: {
      addedObtainable: addedObtainableResources.length,
      sanitizeToRelease: sanitizeToRelease.length,
      releaseToSanitize: releaseToSanitize.length,
      removed: removedResources.length,
    },
    addedObtainableResources,
    sanitizeToRelease,
    releaseToSanitize,
    removedResources,
  };
}
