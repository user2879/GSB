import assert from "node:assert/strict";
import test from "node:test";
import { createReportDiff } from "../scripts/lib/report.mjs";

test("report diff distinguishes newly obtainable and both decision transitions", () => {
  const previous = {
    generatedAt: "2026-12-10T00:00:00.000Z",
    scope: { release: "previous" },
    resources: [
      { path: "/assets/old-map.map", decision: "sanitize", exposureCategories: ["debug-map"] },
      { path: "/assets/recovers.css", decision: "sanitize", exposureCategories: ["source-recoverable"] },
      { path: "/assets/stable.js", decision: "release", exposureCategories: [] },
      { path: "/assets/removed.js", decision: "release", exposureCategories: [] },
    ],
  };
  const current = {
    generatedAt: "2026-12-11T00:00:00.000Z",
    scope: { release: "current" },
    resources: [
      { path: "/assets/new-map.map", decision: "sanitize", exposureCategories: ["debug-map"] },
      { path: "/assets/recovers.css", decision: "release", exposureCategories: [] },
      { path: "/assets/stable.js", decision: "sanitize", exposureCategories: ["inline-internal-address"] },
    ],
  };
  const diff = createReportDiff(previous, current);
  assert.deepEqual(
    diff.addedObtainableResources.map((item) => item.path),
    ["/assets/new-map.map", "/assets/stable.js"],
  );
  assert.deepEqual(
    diff.sanitizeToRelease.map((item) => item.path),
    ["/assets/recovers.css"],
  );
  assert.deepEqual(
    diff.releaseToSanitize.map((item) => item.path),
    ["/assets/stable.js"],
  );
  assert.deepEqual(
    diff.removedResources.map((item) => item.path),
    ["/assets/old-map.map", "/assets/removed.js"],
  );
});

test("report diff compares only path and decision semantics", () => {
  const previous = {
    resources: [
      { path: "/page.html", decision: "sanitize", exposureCategories: ["inline-internal-address"] },
    ],
  };
  const current = {
    resources: [
      { path: "/page.html", decision: "release", exposureCategories: ["inline-internal-address"] },
    ],
  };
  const diff = createReportDiff(previous, current);
  assert.equal(diff.summary.sanitizeToRelease, 1);
  assert.equal(diff.summary.releaseToSanitize, 0);
  assert.equal(diff.summary.addedObtainable, 0);
});
