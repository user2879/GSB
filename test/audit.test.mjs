import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { runAudit } from "../dist/audit.js";
import { makeTreeWritable } from "../dist/converge.js";
import { queryResource } from "../dist/query.js";

test("audit converges declared private data and keeps undeclared exposures in review", async (t) => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "audit-"));
  const host = path.join(root, "host");
  const out = path.join(root, "audit");
  const publicOut = path.join(root, "public");
  await fs.mkdir(path.join(host, "pages"), { recursive: true });
  await fs.mkdir(path.join(host, "assets"), { recursive: true });
  await fs.writeFile(
    path.join(host, "pages/a.html"),
    `<p>public</p><!--# sourceMappingURL=app.js.map --><meta name="preview" content="http://127.0.0.1:4173/__internal__/preview/a">`,
  );
  await fs.writeFile(
    path.join(host, "assets/app.js.map"),
    JSON.stringify({ version: 3, sourcesContent: ["secret"], sources: ["webpack://a.ts"] }),
  );
  await fs.writeFile(
    path.join(host, "assets/ops.js"),
    `const root="__BUILD_ROOT__/ops"; const p="internal-preview://release/a";`,
  );
  const declaration = path.join(root, "scope.txt");
  await fs.writeFile(
    declaration,
    [
      "public page docs-team pages/a.html",
      "internal debug-map build-team assets/app.js.map",
      "internal debug-map build-team assets/app.js.map",
      "",
    ].join("\n"),
  );
  t.after(async () => {
    await makeTreeWritable(publicOut);
    await fs.rm(root, { recursive: true, force: true });
  });

  const result = await runAudit({
    hostRoot: host,
    declarationPath: declaration,
    outDir: out,
    publicOut,
    chunkSize: 64,
    overlapBytes: 128,
  });
  const functionalFailures = result.report.checks.filter(
    (check) => !check.ok && !check.name.startsWith("budget-"),
  );
  assert.deepEqual(functionalFailures, []);
  assert.equal(result.report.metrics.finalExposureCount, 0);
  assert.equal(result.report.metrics.debugMapsAvailable, 0);
  assert.equal(result.report.metrics.reconstructableSourceResources, 0);
  assert.equal(result.report.metrics.internalPathOrPreviewResources, 0);
  assert.equal(result.report.metrics.undeclaredExposureWithoutReview, 0);
  assert.equal(result.report.metrics.resolvedButStillAvailable, 0);
  assert.equal(result.report.metrics.resourceSummaryExposureMismatches, 0);
  assert.ok(result.report.totals.byDisposition["review-required"] > 0);

  const publicFiles = [];
  async function walk(directory, prefix = "") {
    for (const entry of await fs.readdir(directory, { withFileTypes: true })) {
      const resource = prefix ? `${prefix}/${entry.name}` : entry.name;
      if (entry.isDirectory()) await walk(path.join(directory, entry.name), resource);
      else publicFiles.push(resource);
    }
  }
  await walk(publicOut);
  assert.deepEqual(publicFiles, ["pages/a.html"]);
  const page = await fs.readFile(path.join(publicOut, "pages/a.html"), "utf8");
  assert.equal(page.includes("127.0.0.1"), false);
  assert.equal(page.includes("sourceMappingURL"), false);
  const mode = (await fs.stat(path.join(publicOut, "pages/a.html"))).mode;
  assert.equal(mode & 0o222, 0);

  const queried = await queryResource(out, "pages/a.html");
  assert.ok(queried.summary);
  assert.ok(queried.segments.length >= 1);
  assert.ok(queried.exposures.length >= 1);
  assert.ok(queried.exposures.every((exposure) => exposure.resource === "pages/a.html"));
  assert.ok(
    queried.exposures.every(
      (exposure) => exposure.attribution.sourceResource === "pages/a.html",
    ),
  );

  const tasks = await fs.readFile(path.join(out, "owner-tasks.md"), "utf8");
  assert.match(tasks, /Review required \(outside declaration\)/);
  assert.match(tasks, /assets\/ops\.js/);
});
