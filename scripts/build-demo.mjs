import fs from "node:fs/promises";
import path from "node:path";
import { build } from "esbuild";
import { productionBuildOptions } from "../demo/frontend/esbuild.config.mjs";

const MiB = 1024 * 1024;
const KiB = 1024;
const PAGE_COUNT = 120;
const ROOT = path.resolve(".work/demo");

function variantLayout(size) {
  const large = size === 48;
  return {
    label: `${size}miB`,
    totalBytes: size * MiB,
    pageSize: (large ? 32 : 12) * KiB,
    docsJs: (large ? 7.5 : 3) * MiB,
    docsMap: (large ? 8 : 2) * MiB,
    vendorJs: (large ? 7.5 : 2) * MiB,
    vendorMap: (large ? 8 : 1) * MiB,
    css: (large ? 4 : 1) * MiB,
    manifest: (large ? 4 : 0.5) * MiB,
    manual: (large ? 512 : 64) * KiB,
    preview: (large ? 256 : 64) * KiB,
    logo: 4 * KiB,
    ops: 4 * KiB,
  };
}

async function makeWritable(target) {
  let stat;
  try {
    stat = await fs.stat(target);
  } catch {
    return;
  }
  if (!stat.isDirectory()) {
    await fs.chmod(target, 0o644).catch(() => undefined);
    return;
  }
  await fs.chmod(target, 0o755).catch(() => undefined);
  const entries = await fs.readdir(target, { withFileTypes: true });
  for (const entry of entries) await makeWritable(path.join(target, entry.name));
}

async function makeReadOnly(target) {
  const stat = await fs.stat(target);
  if (stat.isFile()) {
    await fs.chmod(target, 0o444);
    return;
  }
  const entries = await fs.readdir(target, { withFileTypes: true });
  for (const entry of entries) await makeReadOnly(path.join(target, entry.name));
  await fs.chmod(target, 0o555);
}

function padCommentTarget(base, targetBytes, marker, commentFactory) {
  const currentBytes = Buffer.byteLength(base, "utf8");
  const missing = targetBytes - currentBytes;
  if (missing < 0) throw new Error(`Base content ${currentBytes} exceeds target ${targetBytes}`);
  if (marker && base.includes(marker)) {
    return base.replace(marker, commentFactory(missing + Buffer.byteLength(marker)));
  }
  return `${base}${commentFactory(missing)}`;
}

function commentOfExactBytes(length) {
  if (length < 5) throw new Error(`Cannot fit a padding comment in ${length} bytes`);
  return `/*${"x".repeat(length - 5)}*/\n`;
}

async function padJavaScript(file, targetBytes) {
  let text = await fs.readFile(file, "utf8");
  const currentBytes = Buffer.byteLength(text, "utf8");
  const missing = targetBytes - currentBytes;
  if (missing < 5) throw new Error(`${file}: no room for build padding`);
  const markerIndex = text.lastIndexOf("//# sourceMappingURL=");
  const padding = commentOfExactBytes(missing);
  text = markerIndex >= 0 ? `${text.slice(0, markerIndex)}${padding}${text.slice(markerIndex)}` : `${text}${padding}`;
  await fs.writeFile(file, text, "utf8");
  const finalBytes = (await fs.stat(file)).size;
  if (finalBytes !== targetBytes) throw new Error(`${file}: expected ${targetBytes}, got ${finalBytes}`);
}

async function resizeSourceMap(file, targetBytes) {
  const map = JSON.parse(await fs.readFile(file, "utf8"));
  map.sourceRoot = "__BUILD_ROOT__/sourcemaps/transformer-manual";
  map.internalPreview = "http://127.0.0.1:4173/__internal__/preview/source-review";
  map.padding = "";
  const baseBytes = Buffer.byteLength(JSON.stringify(map), "utf8");
  const padding = targetBytes - baseBytes;
  if (padding < 0) throw new Error(`${file}: map base exceeds target`);
  map.padding = "x".repeat(padding);
  const serialized = JSON.stringify(map);
  await fs.writeFile(file, serialized, "utf8");
  const finalBytes = (await fs.stat(file)).size;
  if (finalBytes !== targetBytes) {
    map.padding = "x".repeat(padding + targetBytes - finalBytes);
    await fs.writeFile(file, JSON.stringify(map), "utf8");
  }
  const corrected = (await fs.stat(file)).size;
  if (corrected !== targetBytes) throw new Error(`${file}: expected ${targetBytes}, got ${corrected}`);
}

async function writeExactText(file, base, targetBytes, marker = "<!--PAD-->") {
  const text = padCommentTarget(base, targetBytes, marker, commentOfExactBytes);
  await fs.writeFile(file, text, "utf8");
  const bytes = (await fs.stat(file)).size;
  if (bytes !== targetBytes) throw new Error(`${file}: expected ${targetBytes}, got ${bytes}`);
}

function pageHtml(index, owner, layout) {
  const page = String(index).padStart(3, "0");
  const internalPreview =
    index % 17 === 0
      ? `<meta name="internal-preview" content="http://127.0.0.1:4173/__internal__/preview/doc-${page}">`
      : "";
  const mapReference =
    index % 11 === 0 ? "<!--# sourceMappingURL=../assets/docs.js.map -->" : "";
  return `<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="doc-owner" content="${owner}">
<meta name="build-root" content="__BUILD_ROOT__/rendered/pages/doc-${page}.html">
${internalPreview}
<title>变压器检测仪器说明 · 第 ${page} 页</title>
<link rel="stylesheet" href="../assets/docs.css">
<script type="module" src="../assets/vendor.js"></script>
<script type="module" src="../assets/docs.js"></script>
</head>
<body>
<main class="manual-page">
<h1>变压器检测仪器说明 · 第 ${page} 页</h1>
<p>本页用于发布前检查、计量校准、绝缘测试和现场维护流程。</p>
<section><h2>本页负责人</h2><p>${owner}</p></section>
<section><h2>校验项目</h2><p>记录设备编号、测试档位、环境温湿度与校准日期。</p></section>
</main>
${mapReference}
<!--PAD-->
</body>
</html>`;
}

async function buildVariant(size) {
  const layout = variantLayout(size);
  const variantRoot = path.join(ROOT, layout.label);
  const host = path.join(variantRoot, "host");
  await makeWritable(variantRoot);
  await fs.rm(variantRoot, { recursive: true, force: true, maxRetries: 3 });
  await fs.mkdir(path.join(host, "assets"), { recursive: true });
  await fs.mkdir(path.join(host, "pages"), { recursive: true });
  await fs.mkdir(path.join(host, "docs"), { recursive: true });
  await fs.mkdir(path.join(host, "internal"), { recursive: true });

  await build(productionBuildOptions(path.join(host, "assets")));
  await padJavaScript(path.join(host, "assets/docs.js"), layout.docsJs);
  await resizeSourceMap(path.join(host, "assets/docs.js.map"), layout.docsMap);
  await padJavaScript(path.join(host, "assets/vendor.js"), layout.vendorJs);
  await resizeSourceMap(path.join(host, "assets/vendor.js.map"), layout.vendorMap);

  const cssBase = `:root{color-scheme:light;--manual-accent:#0b6b57}\n.manual-hero{background-image:url(file:///workspace/transformer-manual/assets/manual-theme.svg)}\n.manual-page{max-width:72rem;margin:auto;padding:2rem}\n/*# sourceMappingURL=docs.css.map */\n<!--PAD-->`;
  await writeExactText(path.join(host, "assets/docs.css"), cssBase, layout.css, "<!--PAD-->");

  const owners = {};
  const pageRecords = [];
  for (let index = 1; index <= PAGE_COUNT; index += 1) {
    const page = `pages/doc-${String(index).padStart(3, "0")}.html`;
    const owner = `page-team-${String(((index - 1) % 8) + 1).padStart(2, "0")}`;
    owners[page] = owner;
    pageRecords.push({
      resource: page,
      owner,
      title: `变压器检测仪器说明 · 第 ${String(index).padStart(3, "0")} 页`,
      buildSource: `webpack://transformer-manual/pages/doc-${String(index).padStart(3, "0")}.ts`,
    });
    await writeExactText(path.join(host, page), pageHtml(index, owner, layout), layout.pageSize);
  }

  const manifest = {
    schemaVersion: 1,
    generatedBy: "esbuild-production",
    buildRoot: "__BUILD_ROOT__/releases/transformer-manual-2026-12",
    internalPreview: "http://127.0.0.1:4173/__internal__/preview/build-manifest",
    pages: pageRecords,
    assets: {
      css: "assets/docs.css",
      scripts: ["assets/docs.js", "assets/vendor.js"],
      maps: ["assets/docs.js.map", "assets/vendor.js.map"],
    },
    padding: "",
  };
  {
    const file = path.join(host, "build-manifest.json");
    manifest.padding = "";
    const baseBytes = Buffer.byteLength(JSON.stringify(manifest), "utf8");
    manifest.padding = "x".repeat(layout.manifest - baseBytes);
    await fs.writeFile(file, JSON.stringify(manifest), "utf8");
    const actual = (await fs.stat(file)).size;
    if (actual !== layout.manifest) throw new Error(`manifest expected ${layout.manifest}, got ${actual}`);
  }

  const manualBase = "变压器检测仪器现场说明\n\n1. 检查高压输出端口。\n2. 记录校准日期。\n3. 由页面负责人确认发布范围。\n<!--PAD-->";
  await writeExactText(path.join(host, "docs/manual.txt"), manualBase, layout.manual, "<!--PAD-->");

  const logoSvg = `<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32"><circle cx="16" cy="16" r="14" fill="#0b6b57"/></svg>\n<!--PAD-->`;
  await writeExactText(path.join(host, "assets/logo.svg"), logoSvg, layout.logo, "<!--PAD-->");

  const opsBase = `const internalConfig = "__INTERNAL_CONFIG__/ops/dashboard";\nconst previewRoute = "internal-preview://release-console/doc-071";\nexport { internalConfig, previewRoute };\n/*PAD*/`;
  await writeExactText(path.join(host, "assets/ops-notes.js"), opsBase, layout.ops, "/*PAD*/");

  const previewBase = `<!doctype html><meta charset="utf-8"><title>内部预览</title><p>http://127.0.0.1:4173/__internal__/preview/index</p><p>webpack://transformer-manual/preview/index.ts</p><!--PAD-->`;
  await writeExactText(path.join(host, "internal/preview-index.html"), previewBase, layout.preview, "<!--PAD-->");

  const fixedBytes =
    PAGE_COUNT * layout.pageSize +
    layout.docsJs +
    layout.docsMap +
    layout.vendorJs +
    layout.vendorMap +
    layout.css +
    layout.manifest +
    layout.manual +
    layout.preview +
    layout.logo +
    layout.ops;
  const publicDataBytes = layout.totalBytes - fixedBytes;
  if (publicDataBytes < 4 * KiB || publicDataBytes > 8 * MiB) {
    throw new Error(`Invalid public-data size ${publicDataBytes}`);
  }
  await fs.writeFile(path.join(host, "assets/public-data.bin"), Buffer.alloc(publicDataBytes, 0x50));

  const declarationLines = [
    "# public-scope-v1",
    "# syntax: <scope> <kind> <owner> <resource-or-glob>",
  ];
  for (const page of pageRecords) {
    declarationLines.push(`public page ${page.owner} ${page.resource}`);
  }
  declarationLines.push(
    "public style docs-assets assets/docs.css",
    "public script docs-assets assets/docs.js",
    "public script docs-assets assets/vendor.js",
    "public original docs-assets assets/logo.svg",
    "public original docs-assets assets/public-data.bin",
    "public original docs-ops docs/manual.txt",
    "internal debug-map build-team assets/docs.js.map",
    "internal debug-map build-team assets/vendor.js.map",
    "internal build-manifest release-engineering build-manifest.json",
    "internal other preview-team internal/preview-index.html",
  );
  await fs.writeFile(path.join(variantRoot, "public-scope.txt"), `${declarationLines.join("\n")}\n`, "utf8");
  await fs.writeFile(path.join(variantRoot, "owners.json"), `${JSON.stringify({ owners }, null, 2)}\n`, "utf8");

  let fileCount = 0;
  let totalBytes = 0;
  async function count(directory) {
    const entries = await fs.readdir(directory, { withFileTypes: true });
    for (const entry of entries) {
      const absolute = path.join(directory, entry.name);
      if (entry.isDirectory()) await count(absolute);
      else if (entry.isFile()) {
        fileCount += 1;
        totalBytes += (await fs.stat(absolute)).size;
      }
    }
  }
  await count(host);
  if (totalBytes !== layout.totalBytes) {
    throw new Error(`${layout.label}: expected ${layout.totalBytes} bytes, got ${totalBytes}`);
  }

  await fs.writeFile(
    path.join(variantRoot, "fixture.json"),
    `${JSON.stringify({ size: layout.label, totalBytes, fileCount, pageCount: PAGE_COUNT }, null, 2)}\n`,
    "utf8",
  );
  await makeReadOnly(host);
  return { variantRoot, host, totalBytes, fileCount, pageCount: PAGE_COUNT };
}

async function main() {
  await fs.mkdir(ROOT, { recursive: true });
  const results = [];
  for (const size of [12, 48]) results.push(await buildVariant(size));
  process.stdout.write(`${JSON.stringify(results, null, 2)}\n`);
}

main().catch((error) => {
  process.stderr.write(`build-demo failed: ${error instanceof Error ? error.stack : String(error)}\n`);
  process.exitCode = 1;
});
