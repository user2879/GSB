import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { parseDeclarationFile } from "../dist/declaration.js";
import { bestDeclarationEntry } from "../dist/util.js";

test("line, section, key=value, YAML and JSON declarations parse consistently", async (t) => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "declaration-"));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const texts = [
    "public page docs-team pages/*.html\ninternal debug-map build-team assets/*.map\n",
    "[public]\npages/*.html kind=page owner=docs-team\n[internal]\nassets/*.map kind=debug-map owner=build-team\n",
    "scope=public kind=page owner=docs-team resource=pages/*.html\nscope=internal kind=debug-map owner=build-team resource=assets/*.map\n",
    "- resource: pages/*.html\n  scope: public\n  kind: page\n  owner: docs-team\n- resource: assets/*.map\n  scope: internal\n  kind: debug-map\n  owner: build-team\n",
    JSON.stringify([
      { resource: "pages/*.html", scope: "public", kind: "page", owner: "docs-team" },
      { resource: "assets/*.map", scope: "internal", kind: "debug-map", owner: "build-team" },
    ]),
  ];
  for (let index = 0; index < texts.length; index += 1) {
    const file = path.join(root, `scope-${index}.txt`);
    await fs.writeFile(file, texts[index]);
    const declaration = await parseDeclarationFile(file);
    assert.equal(declaration.entries.length, 2);
    assert.deepEqual(
      declaration.entries.map((entry) => [entry.resource, entry.scope, entry.kind, entry.owner]),
      [
        ["pages/*.html", "public", "page", "docs-team"],
        ["assets/*.map", "internal", "debug-map", "build-team"],
      ],
    );
  }
});

test("exact declaration entry wins over a broad glob", async (t) => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "declaration-precedence-"));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const file = path.join(root, "scope.txt");
  await fs.writeFile(
    file,
    "public page docs-team pages/*.html\npublic script docs-team assets/*.js\ninternal debug-map build-team assets/app.js.map\n",
  );
  const declaration = await parseDeclarationFile(file);
  assert.equal(bestDeclarationEntry("assets/app.js.map", declaration)?.scope, "internal");
  assert.equal(bestDeclarationEntry("assets/app.js", declaration)?.scope, "public");
});
