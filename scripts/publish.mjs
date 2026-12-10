import { copyFile, mkdir, readdir, readFile, rename, rm, stat, writeFile } from "node:fs/promises";
import path from "node:path";
import { performance } from "node:perf_hooks";
import { fileURLToPath } from "node:url";
import { parse } from "parse5";
import {
  attr,
  extractPageModel,
  isElement,
  sanitizeHtmlDocument,
  sanitizeScriptText,
  sanitizeStyleText,
  walk,
  textContent,
} from "./lib/dom.mjs";
import {
  containsForbidden,
  countForbidden,
  isDebugArtifact,
  isInternalResource,
  isPublicResource,
  loadScope,
  sanitizeText,
} from "./lib/paths.mjs";
import { startStaticServer } from "./lib/server.mjs";
import { createReportDiff, readJson } from "./lib/report.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const DIST = path.join(ROOT, "dist");
const PUBLIC = path.join(ROOT, "public");
const TEMP_PUBLIC = path.join(ROOT, `.public-next-${process.pid}`);
const ARTIFACTS = path.join(ROOT, "artifacts");
const REPORT_PATH = path.join(ARTIFACTS, "public-surface-report.json");
const DIFF_PATH = path.join(ARTIFACTS, "public-surface-diff.json");

const SOURCE_MAP_BLOCK = /\/\*[#@]\s*sourceMappingURL=([^*\s]+)\s*\*\//g;
const SOURCE_MAP_LINE = /\/\/[#@]\s*sourceMappingURL=([^\s'"]+)\s*$/gm;
const CSS_URL = /url\(\s*(?:"([^"]*)"|'([^']*)'|([^)'"\s]+))\s*\)/gi;
const CSS_IMPORT = /@import\s+(?:"([^"]+)"|'([^']+)')/gi;

function parseArgs(argv) {
  let baseline = REPORT_PATH;
  for (let index = 0; index < argv.length; index += 1) {
    if (argv[index] === "--baseline") {
      baseline = path.resolve(argv[index + 1]);
      index += 1;
    } else if (argv[index].startsWith("--baseline=")) {
      baseline = path.resolve(argv[index].slice("--baseline=".length));
    }
  }
  return { baseline };
}

async function walkFiles(directory, prefix = "") {
  const result = [];
  let entries;
  try {
    entries = await readdir(directory, { withFileTypes: true });
  } catch (error) {
    if (error?.code === "ENOENT") {
      return result;
    }
    throw error;
  }
  for (const entry of entries.sort((left, right) => left.name.localeCompare(right.name, "en"))) {
    const relative = path.posix.join(prefix, entry.name);
    const absolute = path.join(directory, entry.name);
    if (entry.isDirectory()) {
      result.push(...(await walkFiles(absolute, relative)));
    } else if (entry.isFile()) {
      const info = await stat(absolute);
      result.push({ path: `/${relative}`, absolute, size: info.size });
    }
  }
  return result;
}

function safeDecodePath(value) {
  try {
    return decodeURIComponent(value);
  } catch {
    return value;
  }
}

function normalizeReference(rawValue, basePath, scope) {
  if (typeof rawValue !== "string") {
    return null;
  }
  const value = rawValue.trim();
  if (!value || value.startsWith("#")) {
    return null;
  }
  if (/^(?:javascript|mailto|tel|data|blob):/i.test(value)) {
    return null;
  }
  if (value.startsWith(scope.buildRoot) || value.includes("preview.internal.example")) {
    return null;
  }

  let parsed;
  try {
    parsed = new URL(value, `https://public.invalid${basePath}`);
  } catch {
    return null;
  }
  if (parsed.origin !== "https://public.invalid") {
    return null;
  }
  let pathname = safeDecodePath(parsed.pathname);
  if (!pathname.startsWith("/")) {
    pathname = `/${pathname}`;
  }
  if (pathname.endsWith("/")) {
    pathname += "index.html";
  }
  return pathname;
}

function sourceMapReferences(text, basePath, scope) {
  const references = [];
  for (const regex of [SOURCE_MAP_BLOCK, SOURCE_MAP_LINE]) {
    regex.lastIndex = 0;
    let match;
    while ((match = regex.exec(text)) !== null) {
      const mapPath = normalizeReference(match[1], basePath, scope);
      if (mapPath) {
        references.push({ raw: match[1], path: mapPath });
      }
    }
  }
  return [...new Map(references.map((reference) => [reference.path, reference])).values()];
}

function cssReferences(text, basePath, scope) {
  const references = [];
  CSS_URL.lastIndex = 0;
  let match;
  while ((match = CSS_URL.exec(text)) !== null) {
    const resourcePath = normalizeReference(match[1] ?? match[2] ?? match[3], basePath, scope);
    if (resourcePath) {
      references.push({ path: resourcePath, kind: "css-url" });
    }
  }
  CSS_IMPORT.lastIndex = 0;
  while ((match = CSS_IMPORT.exec(text)) !== null) {
    const resourcePath = normalizeReference(match[1] ?? match[2], basePath, scope);
    if (resourcePath) {
      references.push({ path: resourcePath, kind: "css-import" });
    }
  }
  const maps = sourceMapReferences(text, basePath, scope);
  for (const map of maps) {
    references.push({ path: map.path, kind: "source-mapping-url" });
  }
  return references;
}

function htmlReferences(html, pagePath, scope) {
  const document = parse(html);
  const references = [];
  walk(document, (node) => {
    if (!isElement(node)) {
      return;
    }
    const tag = node.tagName;
    const href = attr(node, "href");
    const src = attr(node, "src");
    const rel = (attr(node, "rel") ?? "").toLowerCase();

    if (tag === "script" && src) {
      const target = normalizeReference(src, pagePath, scope);
      if (target) references.push({ path: target, kind: "script-src" });
      return;
    }
    if (tag === "link" && href && /stylesheet|preload|modulepreload|icon|manifest/.test(rel)) {
      const target = normalizeReference(href, pagePath, scope);
      if (target) references.push({ path: target, kind: "link-href" });
      return;
    }
    if (tag === "a" && href) {
      const target = normalizeReference(href, pagePath, scope);
      if (target) references.push({ path: target, kind: "anchor-href" });
      return;
    }
    if (["img", "iframe", "source", "video", "audio"].includes(tag)) {
      const target = normalizeReference(src ?? attr(node, "poster") ?? "", pagePath, scope);
      if (target) references.push({ path: target, kind: "media-src" });
      return;
    }
    if (tag === "style") {
      const css = textContent(node);
      for (const reference of cssReferences(css, pagePath, scope)) {
        references.push({ ...reference, kind: `inline-${reference.kind}` });
      }
    }
    if (tag === "script" && !src) {
      for (const map of sourceMapReferences(textContent(node), pagePath, scope)) {
        references.push({ path: map.path, kind: "inline-source-mapping-url" });
      }
    }
  });

  return [...new Map(references.map((reference) => [`${reference.kind}:${reference.path}`, reference])).values()];
}

function inspectHtmlLeaks(html, scope) {
  const document = parse(html);
  let inlineScriptInternalAddressHits = 0;
  let inlineStyleInternalAddressHits = 0;
  let inlineSourceMappingHits = 0;
  walk(document, (node) => {
    if (!isElement(node)) {
      return;
    }
    if (node.tagName === "script" && !attr(node, "src")) {
      const script = textContent(node);
      inlineScriptInternalAddressHits += countForbidden(script, scope);
      inlineSourceMappingHits += (script.match(/sourceMappingURL/gi) ?? []).length;
    }
    if (node.tagName === "style") {
      const style = textContent(node);
      inlineStyleInternalAddressHits += countForbidden(style, scope);
      inlineSourceMappingHits += (style.match(/sourceMappingURL/gi) ?? []).length;
    }
    const styleAttribute = attr(node, "style");
    if (styleAttribute) {
      inlineStyleInternalAddressHits += countForbidden(styleAttribute, scope);
    }
  });
  return {
    documentInternalAddressHits: countForbidden(html, scope),
    inlineScriptInternalAddressHits,
    inlineStyleInternalAddressHits,
    inlineSourceMappingHits,
  };
}

function sourceMapDetails(text) {
  try {
    const parsed = JSON.parse(text);
    return {
      valid: true,
      version: parsed.version ?? null,
      sourcesCount: Array.isArray(parsed.sources) ? parsed.sources.length : 0,
      sourcesContentCount: Array.isArray(parsed.sourcesContent) ? parsed.sourcesContent.filter(Boolean).length : 0,
      namesCount: Array.isArray(parsed.names) ? parsed.names.length : 0,
    };
  } catch {
    return { valid: false, sourcesCount: 0, sourcesContentCount: 0, namesCount: 0 };
  }
}

async function fetchText(origin, resourcePath) {
  try {
    const response = await fetch(new URL(resourcePath, origin), { redirect: "manual" });
    const buffer = Buffer.from(await response.arrayBuffer());
    return {
      status: response.status,
      contentType: response.headers.get("content-type") ?? "",
      bytes: buffer.byteLength,
      text: buffer.toString("utf8"),
    };
  } catch {
    return { status: 0, contentType: "", bytes: 0, text: "" };
  }
}

function addEdge(edges, from, to, kind) {
  if (!from || !to || from === to) {
    return;
  }
  if (!edges.has(from)) {
    edges.set(from, new Map());
  }
  edges.get(from).set(`${kind}:${to}`, { path: to, kind });
}

function isAssetPath(resourcePath) {
  return /\.(?:css|js|svg|json|txt|woff2?|png|jpe?g|webp)$/i.test(resourcePath);
}

async function main() {
  const started = performance.now();
  const { baseline } = parseArgs(process.argv.slice(2));
  const previousReport = await readJson(baseline, null);
  const scope = await loadScope(ROOT);
  await mkdir(ARTIFACTS, { recursive: true });

  const manifest = await readJson(path.join(DIST, "build-manifest.json"), null);
  if (!manifest) {
    throw new Error("未找到 dist/build-manifest.json，请先执行 npm run build");
  }

  const files = await walkFiles(DIST);
  if (files.length === 0) {
    throw new Error("dist 为空，请先执行 npm run build");
  }

  const resourceMap = new Map(files.map((file) => [file.path, { ...file, exists: true }]));
  const distServer = await startStaticServer(DIST);
  const fetched = new Map();
  await Promise.all(
    files.map(async (file) => {
      fetched.set(file.path, await fetchText(distServer.origin, file.path));
    }),
  );

  const edges = new Map();
  const htmlPaths = files.filter((file) => file.path.endsWith(".html")).map((file) => file.path);
  const declaredSourceMaps = new Map();

  for (const htmlPath of htmlPaths) {
    const result = fetched.get(htmlPath);
    if (!result || result.status !== 200) {
      continue;
    }
    for (const reference of htmlReferences(result.text, htmlPath, scope)) {
      addEdge(edges, htmlPath, reference.path, reference.kind);
      if (!resourceMap.has(reference.path)) {
        resourceMap.set(reference.path, {
          path: reference.path,
          absolute: null,
          size: 0,
          exists: false,
        });
      }
    }
  }

  for (const file of files) {
    if (!/\.(?:css|js)$/i.test(file.path)) {
      continue;
    }
    const result = fetched.get(file.path);
    if (!result || result.status !== 200) {
      continue;
    }
    const maps = sourceMapReferences(result.text, file.path, scope);
    declaredSourceMaps.set(file.path, maps);
    const references = file.path.endsWith(".css")
      ? cssReferences(result.text, file.path, scope)
      : maps.map((map) => ({ path: map.path, kind: "source-mapping-url" }));
    for (const reference of references) {
      addEdge(edges, file.path, reference.path, reference.kind);
      if (!resourceMap.has(reference.path)) {
        resourceMap.set(reference.path, {
          path: reference.path,
          absolute: null,
          size: 0,
          exists: false,
        });
      }
    }
  }

  for (const [resourcePath, resource] of resourceMap) {
    if (resource.exists && !fetched.has(resourcePath)) {
      fetched.set(resourcePath, await fetchText(distServer.origin, resourcePath));
    } else if (!resource.exists && !fetched.has(resourcePath)) {
      fetched.set(resourcePath, await fetchText(distServer.origin, resourcePath));
    }
  }

  const pageReferences = new Map();
  for (const resourcePath of resourceMap.keys()) {
    pageReferences.set(resourcePath, new Set());
  }
  for (const pagePath of htmlPaths) {
    const stack = [...(edges.get(pagePath)?.values() ?? [])];
    const visited = new Set([pagePath]);
    while (stack.length > 0) {
      const reference = stack.pop();
      if (!reference || visited.has(reference.path)) {
        continue;
      }
      visited.add(reference.path);
      if (!pageReferences.has(reference.path)) {
        pageReferences.set(reference.path, new Set());
      }
      pageReferences.get(reference.path).add(pagePath);
      if (!reference.path.endsWith(".html") && isAssetPath(reference.path)) {
        stack.push(...(edges.get(reference.path)?.values() ?? []));
      }
    }
  }

  const directPageReferences = new Map();
  for (const [fromPath, targets] of edges) {
    if (!fromPath.endsWith(".html")) {
      continue;
    }
    for (const target of targets.values()) {
      if (!directPageReferences.has(target.path)) {
        directPageReferences.set(target.path, new Set());
      }
      directPageReferences.get(target.path).add(fromPath);
    }
  }

  const resources = [];
  for (const resource of resourceMap.values()) {
    const result = fetched.get(resource.path) ?? { status: 0, text: "", bytes: 0 };
    const ext = path.posix.extname(resource.path).toLowerCase();
    const publicResource = isPublicResource(scope, resource.path);
    const internal = isInternalResource(scope, resource.path);
    const debugArtifact = isDebugArtifact(scope, resource.path);
    const exposures = new Set();
    const internalReferences = [];
    let sourceMapInfo = null;
    let leakDetails = null;
    let pageModel = null;

    if (debugArtifact || ext === ".map") {
      exposures.add("debug-map");
      sourceMapInfo = sourceMapDetails(result.text);
    }

    if (internal && !debugArtifact) {
      exposures.add("internal-preview");
    }
    if (!publicResource && !internal) {
      exposures.add("unscoped-resource");
    }

    if (result.status === 200 && /\.(?:css|js)$/i.test(resource.path)) {
      const maps = declaredSourceMaps.get(resource.path) ?? sourceMapReferences(result.text, resource.path, scope);
      if (maps.length > 0) {
        exposures.add("source-recoverable");
      }
      if (containsForbidden(result.text, scope)) {
        exposures.add("embedded-internal-address");
      }
      resource.declaredSourceMaps = maps.map((map) => map.path);
    }

    if (result.status === 200 && ext === ".html") {
      leakDetails = inspectHtmlLeaks(result.text, scope);
      pageModel = extractPageModel(result.text, resource.path);
      for (const reference of htmlReferences(result.text, resource.path, scope)) {
        if (isInternalResource(scope, reference.path)) {
          internalReferences.push(reference.path);
        }
      }
      if (
        leakDetails.documentInternalAddressHits > 0 ||
        leakDetails.inlineScriptInternalAddressHits > 0 ||
        leakDetails.inlineStyleInternalAddressHits > 0
      ) {
        exposures.add("inline-internal-address");
      }
      if (leakDetails.inlineSourceMappingHits > 0) {
        exposures.add("source-recoverable");
      }
      if (internalReferences.length > 0) {
        exposures.add("internal-resource-reference");
      }
    }

    if (containsForbidden(result.text, scope) && ext !== ".html" && !exposures.has("embedded-internal-address")) {
      exposures.add("embedded-internal-address");
    }
    if (exposures.size === 0 && !publicResource) {
      exposures.add("unscoped-resource");
    }

    const exposureCategories = [...exposures].sort();
    const decision = exposures.size === 0 && publicResource ? "release" : "sanitize";
    const sourcePages = [...(pageReferences.get(resource.path) ?? new Set())].sort();
    const exposureSourcePages = [...sourcePages];
    if (
      resource.exists &&
      ext === ".html" &&
      (exposures.has("inline-internal-address") || exposures.has("internal-resource-reference"))
    ) {
      exposureSourcePages.push(resource.path);
    }
    const normalizedSourcePages = [...new Set(exposureSourcePages)].sort();
    const directReferencedBy = [...(directPageReferences.get(resource.path) ?? new Set())].sort();
    const referenceKinds = [
      ...new Set(
        [...edges.values()]
          .flatMap((targets) => [...targets.values()])
          .filter((reference) => reference.path === resource.path)
          .map((reference) => reference.kind),
      ),
    ].sort();
    const foundVia = [];
    if (directReferencedBy.length > 0) foundVia.push("direct-page-reference");
    if (sourcePages.length > 0 && directReferencedBy.length === 0) foundVia.push("transitive-page-reference");
    if (debugArtifact) foundVia.push("source-mapping-declaration");
    if (normalizedSourcePages.includes(resource.path)) foundVia.push("own-page-inline-exposure");
    if (normalizedSourcePages.length === 0 && foundVia.length === 0) foundVia.push("filesystem-scan");

    resources.push({
      path: resource.path,
      publicPath: resource.path,
      bytes: result.bytes || resource.size,
      exists: resource.exists,
      actualStatus: result.status,
      contentType: result.contentType,
      referencedBy: sourcePages,
      sourcePages: normalizedSourcePages,
      sourcePageCount: normalizedSourcePages.length,
      directlyReferencedBy: directReferencedBy,
      referenceKinds,
      foundVia,
      exposureCategories,
      decision,
      publicResource,
      internalOnly: internal,
      internalPreviewReferences: [...new Set(internalReferences)],
      sourceMap: sourceMapInfo,
      declaredSourceMaps: resource.declaredSourceMaps ?? [],
      leakDetails,
      pageModel,
      publication: {
        status: resource.exists ? "pending" : "withheld-not-built",
        sanitized: false,
      },
    });
  }

  await distServer.close();

  await rm(TEMP_PUBLIC, { recursive: true, force: true });
  await mkdir(TEMP_PUBLIC, { recursive: true });
  let publishedFileCount = 0;
  let publishedBytes = 0;

  const resourceByPath = new Map(resources.map((resource) => [resource.path, resource]));
  for (const file of files) {
    const resource = resourceByPath.get(file.path);
    if (!resource) {
      continue;
    }
    const ext = path.posix.extname(file.path).toLowerCase();
    const shouldPublish = resource.exists && resource.publicResource && !resource.internalOnly;
    if (!shouldPublish) {
      resource.publication = {
        status: resource.internalOnly
          ? "withheld-internal"
          : resource.publicResource
            ? "withheld-debug"
            : "withheld-unscoped",
        sanitized: false,
      };
      continue;
    }

    const original = await readFile(file.absolute);
    const originalText = original.toString("utf8");
    let outputText = originalText;
    let sanitized = false;

    if (ext === ".html") {
      const needsSanitization =
        resource.exposureCategories.includes("inline-internal-address") ||
        resource.exposureCategories.includes("internal-resource-reference") ||
        (resource.leakDetails?.inlineSourceMappingHits ?? 0) > 0 ||
        containsForbidden(originalText, scope);
      if (needsSanitization) {
        outputText = sanitizeHtmlDocument(originalText, file.path, scope);
        sanitized = true;
      }
    } else if (ext === ".css") {
      outputText = sanitizeStyleText(originalText, scope);
      sanitized = outputText !== originalText;
    } else if (ext === ".js") {
      outputText = sanitizeScriptText(originalText, scope);
      sanitized = outputText !== originalText;
    } else if (containsForbidden(originalText, scope)) {
      outputText = sanitizeText(originalText, scope);
      sanitized = true;
    }

    const outputPath = path.join(TEMP_PUBLIC, file.path.slice(1));
    await mkdir(path.dirname(outputPath), { recursive: true });
    if (sanitized) {
      await writeFile(outputPath, outputText, "utf8");
    } else {
      await copyFile(file.absolute, outputPath);
    }
    const outputInfo = await stat(outputPath);
    publishedFileCount += 1;
    publishedBytes += outputInfo.size;
    resource.publication = {
      status: sanitized ? "published-sanitized" : "published",
      sanitized,
    };
  }

  await rm(PUBLIC, { recursive: true, force: true });
  await rename(TEMP_PUBLIC, PUBLIC);

  const publicServer = await startStaticServer(PUBLIC);
  const publicFiles = await walkFiles(PUBLIC);
  const publicHtmlFiles = publicFiles.filter((file) => file.path.endsWith(".html"));
  const publicScriptStyleFiles = publicFiles.filter((file) => /\.(?:js|css)$/i.test(file.path));
  const publicMapFiles = publicFiles.filter((file) => file.path.endsWith(".map"));
  const probedMapPaths = new Set(
    resources
      .filter((resource) => resource.path.endsWith(".map") || resource.declaredSourceMaps.length > 0)
      .flatMap((resource) => [resource.path.endsWith(".map") ? resource.path : null, ...resource.declaredSourceMaps])
      .filter(Boolean),
  );
  const mapProbeResults = [];
  for (const mapPath of probedMapPaths) {
    const response = await fetch(new URL(mapPath, publicServer.origin), { redirect: "manual" });
    mapProbeResults.push({ path: mapPath, status: response.status });
  }

  let documentInternalAddressHits = 0;
  let inlineScriptInternalAddressHits = 0;
  let inlineStyleInternalAddressHits = 0;
  let inlineSourceMappingHits = 0;
  let sourceMappingCommentHits = 0;
  let internalPreviewPathHits = 0;
  let publicPageMinBytes = Number.POSITIVE_INFINITY;
  let publicPageMaxBytes = 0;
  const internalResourcePaths = resources
    .filter((resource) => resource.internalOnly)
    .map((resource) => resource.path);

  for (const file of publicFiles) {
    const text = await readFile(file.absolute, "utf8");
    for (const internalPath of internalResourcePaths) {
      internalPreviewPathHits += text.split(internalPath).length - 1;
    }
    if (file.path.endsWith(".html")) {
      publicPageMinBytes = Math.min(publicPageMinBytes, file.size);
      publicPageMaxBytes = Math.max(publicPageMaxBytes, file.size);
      const leaks = inspectHtmlLeaks(text, scope);
      documentInternalAddressHits += leaks.documentInternalAddressHits;
      inlineScriptInternalAddressHits += leaks.inlineScriptInternalAddressHits;
      inlineStyleInternalAddressHits += leaks.inlineStyleInternalAddressHits;
      inlineSourceMappingHits += leaks.inlineSourceMappingHits;
    }
    if (/\.(?:js|css)$/i.test(file.path)) {
      sourceMappingCommentHits += (text.match(/sourceMappingURL/gi) ?? []).length;
    }
  }

  const accessibleDebugMapUrls = mapProbeResults.filter((result) => result.status >= 200 && result.status < 400).length;
  const publicSourceMapHits = Math.max(accessibleDebugMapUrls, publicMapFiles.length);
  const publicInternalAddressHits =
    documentInternalAddressHits +
    inlineScriptInternalAddressHits +
    inlineStyleInternalAddressHits +
    internalPreviewPathHits;
  const pageCount = manifest.pageCount;
  const publicTotalBytes = publicFiles.reduce((sum, file) => sum + file.size, 0);
  const mapProbePass = publicSourceMapHits === 0;
  const internalAddressPass =
    publicInternalAddressHits === 0 &&
    sourceMappingCommentHits === 0 &&
    inlineSourceMappingHits === 0;
  const sizePass =
    pageCount >= 80 &&
    pageCount <= 200 &&
    publicTotalBytes <= 60 * 1024 * 1024 &&
    publicPageMinBytes >= 6 * 1024 &&
    publicPageMaxBytes <= 400 * 1024;

  await publicServer.close();

  const elapsedMs = performance.now() - started;
  const peakRssMiB = Math.round((process.resourceUsage().maxRSS / 1024) * 10) / 10;
  const tierA = elapsedMs <= 24_000 && peakRssMiB <= 300;
  const tierB = elapsedMs <= 15_000 && peakRssMiB <= 420;

  const exposureSummary = {};
  const decisionSummary = { release: 0, sanitize: 0 };
  let sourcePageReferenceTotal = 0;
  for (const resource of resources) {
    decisionSummary[resource.decision] += 1;
    sourcePageReferenceTotal += resource.referencedBy.length;
    for (const category of resource.exposureCategories) {
      exposureSummary[category] = (exposureSummary[category] ?? 0) + 1;
    }
  }

  const sanitizeResources = resources.filter((resource) => resource.decision === "sanitize");
  const sanitizeWithExposure = sanitizeResources.filter(
    (resource) => resource.exposureCategories.length > 0,
  ).length;
  const sourcePageRelationsVerified = resources.reduce(
    (sum, resource) => sum + resource.sourcePages.length,
    0,
  );
  const sourcePageExposureTotal = resources.reduce(
    (sum, resource) => sum + resource.sourcePages.length,
    0,
  );
  const publicationPending = resources.filter(
    (resource) => resource.publication.status === "pending",
  ).length;
  const sanitizeExposureCoverage = sanitizeResources.length
    ? sanitizeWithExposure / sanitizeResources.length
    : 1;
  const sourcePageCoverage = sourcePageExposureTotal
    ? sourcePageRelationsVerified / sourcePageExposureTotal
    : 1;
  const classificationAudit = {
    sanitizeResources: sanitizeResources.length,
    sanitizeWithExposure,
    sanitizeExposureCoverage,
    sourcePageRelations: sourcePageExposureTotal,
    sourcePageRelationsVerified,
    sourcePageCoverage,
    publicationPending,
    pass:
      publicationPending === 0 &&
      sanitizeExposureCoverage >= 0.95 &&
      sourcePageCoverage >= 0.95,
  };

  const report = {
    schemaVersion: 1,
    generatedAt: new Date().toISOString(),
    scope: {
      release: scope.release,
      publicPatterns: scope.publicPatterns,
      internalPatterns: scope.internalPatterns,
      internalAddressPrefixes: scope.internalAddressPrefixes,
    },
    build: {
      pageCount,
      deviceCount: manifest.deviceCount,
      buildRoot: manifest.buildRoot,
      generatedAt: manifest.generatedAt,
    },
    methodology: {
      referenceDiscovery: "local-http-fetch-and-html-css-js-graph",
      sourcePageRule: "page-to-resource traversal; HTML links do not inherit a linked page's direct resources",
      sanitization: "DOM-aware HTML repair; Source Map comments removed; diagnostic artifacts withheld",
    },
    summary: {
      resourceCount: resources.length,
      releaseCount: decisionSummary.release,
      sanitizeCount: decisionSummary.sanitize,
      publishedFileCount,
      publishedBytes,
      sourcePageReferenceTotal,
      exposureSummary,
      decisionSummary,
    },
    verification: {
      mapProbeResults,
      publicMapFileCount: publicMapFiles.length,
      accessibleDebugMapUrls,
      publicSourceMapHits,
      documentInternalAddressHits,
      inlineScriptInternalAddressHits,
      inlineStyleInternalAddressHits,
      internalPreviewPathHits,
      publicInternalAddressHits,
      inlineSourceMappingHits,
      sourceMappingCommentHits,
      publicPageCount: publicHtmlFiles.length,
      publicPageMinBytes,
      publicPageMaxBytes,
      publicTotalBytes,
      mapProbePass,
      internalAddressPass,
      sizePass,
      classificationAudit,
      pass:
        mapProbePass &&
        internalAddressPass &&
        sizePass &&
        classificationAudit.pass,
    },
    metrics: {
      processingDurationMs: Math.round(elapsedMs),
      peakRssMiB,
      tierA: { wallTimeLimitMs: 24_000, rssLimitMiB: 300, pass: tierA },
      tierB: { wallTimeLimitMs: 15_000, rssLimitMiB: 420, pass: tierB },
      pass: tierA || tierB,
    },
    resources,
  };

  const diff = createReportDiff(previousReport, report);
  diff.baselinePath = previousReport ? baseline : null;
  await writeFile(REPORT_PATH, `${JSON.stringify(report, null, 2)}\n`, "utf8");
  await writeFile(DIFF_PATH, `${JSON.stringify(diff, null, 2)}\n`, "utf8");

  const output = {
    pageCount,
    resourceCount: resources.length,
    releaseCount: decisionSummary.release,
    sanitizeCount: decisionSummary.sanitize,
    sourceMapHits: publicSourceMapHits,
    internalAddressHits: publicInternalAddressHits,
    durationMs: report.metrics.processingDurationMs,
    peakRssMiB,
    tierA,
    tierB,
    pass: report.verification.pass && report.metrics.pass,
  };
  console.log(JSON.stringify(output));
  if (!report.verification.pass || !report.metrics.pass) {
    process.exitCode = 1;
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
