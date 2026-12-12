import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { scanTree } from "../dist/scanner.js";

function fingerprint(exposure) {
  return [
    exposure.resource,
    exposure.byteStart,
    exposure.byteEnd,
    exposure.category,
    exposure.pattern,
  ].join("|");
}

async function makeFixture() {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "exposure-scan-"));
  await fs.mkdir(path.join(root, "pages"), { recursive: true });
  await fs.mkdir(path.join(root, "assets"), { recursive: true });
  const marker = "//# sourceMappingURL=";
  const prefix = Buffer.alloc(4096 - marker.length, 0x78);
  const first = Buffer.concat([
    prefix,
    Buffer.from(marker),
    Buffer.from("../../assets/app.js.map\nhttp://127.0.0.1:4173/__internal__/preview/page-1\n"),
  ]);
  await fs.writeFile(path.join(root, "pages/a.html"), first);
  await fs.writeFile(
    path.join(root, "pages/b.html"),
    Buffer.from(`<p>${"y".repeat(5000)}</p>\nconst p="__BUILD_ROOT__/release/42";\n`),
  );
  await fs.writeFile(
    path.join(root, "assets/app.js.map"),
    JSON.stringify({
      version: 3,
      sources: ["webpack://manual/src/app.ts"],
      sourcesContent: ["export const internal = '__BUILD_ROOT__/src';"],
    }),
  );
  return root;
}

test("whole-file and arbitrary chunk scans merge to identical records", async (t) => {
  const root = await makeFixture();
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const modes = [2 ** 52, 3, 7, 1024, 4093, 65537];
  let baseline = null;
  for (const chunkSize of modes) {
    const segments = [];
    const result = await scanTree(root, {
      chunkSize,
      overlapBytes: 8192,
      onSegment: (segment) => {
        segments.push(segment);
      },
    });
    const fingerprints = result.exposures.map(fingerprint).sort();
    if (baseline === null) {
      baseline = fingerprints;
    } else {
      assert.deepEqual(fingerprints, baseline, `records changed at chunkSize=${chunkSize}`);
    }
    assert.equal(result.exposures.length, 7);
    for (const resource of result.resources) {
      const resourceSegments = segments
        .filter((segment) => segment.resource === resource.resource)
        .sort((left, right) => left.byteStart - right.byteStart);
      assert.equal(resourceSegments[0]?.byteStart, 0);
      assert.equal(resourceSegments.at(-1)?.byteEnd, resource.size);
      for (let index = 1; index < resourceSegments.length; index += 1) {
        assert.equal(resourceSegments[index].byteStart, resourceSegments[index - 1].byteEnd);
      }
    }
  }
});

test("sourceMappingURL split at segment boundary keeps the referencing resource and byte range", async (t) => {
  const root = await makeFixture();
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const result = await scanTree(root, { chunkSize: 4096, overlapBytes: 4096 });
  const sourceMap = result.exposures.find(
    (exposure) => exposure.resource === "pages/a.html" && exposure.pattern === "sourceMappingURL",
  );
  assert.ok(sourceMap);
  assert.equal(sourceMap.byteStart, 4096);
  assert.equal(sourceMap.byteEnd, 4096 + Buffer.byteLength("../../assets/app.js.map"));
  assert.equal(sourceMap.category, "debug-map");
});

test("a newly inserted internal config reference belongs to the page that contains it", async (t) => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "exposure-owner-"));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  await fs.mkdir(path.join(root, "pages"), { recursive: true });
  await fs.writeFile(path.join(root, "pages/left.html"), Buffer.alloc(6000, 0x6c));
  const token = "__INTERNAL_CONFIG__/release/new-config-77";
  const prefix = Buffer.from("<p>owner page</p>\n");
  await fs.writeFile(
    path.join(root, "pages/right.html"),
    Buffer.concat([prefix, Buffer.from(`const value="${token}";\n`), Buffer.alloc(5000, 0x72)]),
  );
  for (const chunkSize of [17, 4096, 2 ** 52]) {
    const result = await scanTree(root, { chunkSize, overlapBytes: 8192 });
    const exposure = result.exposures.find((item) => item.value.includes(token));
    assert.ok(exposure, `token missing at chunkSize=${chunkSize}`);
    assert.equal(exposure.resource, "pages/right.html");
    assert.equal(exposure.byteStart, prefix.length + Buffer.byteLength('const value="'));
    assert.equal(
      exposure.byteEnd,
      exposure.byteStart + Buffer.byteLength(token),
    );
    assert.equal(exposure.category, "internal-path");
    assert.ok(!result.exposures.some((item) => item.resource === "pages/left.html"));
  }
});
