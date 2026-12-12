import type { DetectedExposure, ExposureCategory, ResourceKind } from "./types.js";
import { MAX_TOKEN_BYTES } from "./util.js";

const TERMINATORS = new Set<number>([
  0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x20,
  0x22, 0x27, 0x3c, 0x3e, 0x60,
  0x28, 0x29, 0x5b, 0x5d, 0x7b, 0x7d,
  0x2c, 0x3b, 0x5c,
]);

const PRIORITY: Record<ExposureCategory, number> = {
  "debug-map": 100,
  "internal-preview": 90,
  "source-content": 80,
  "internal-path": 70,
};

export interface DetectWindowOptions {
  resource: string;
  resourceKind: ResourceKind;
  /** Absolute offset represented by buffer byte zero. */
  baseOffset: number;
  /** Exclusive end of the complete file. */
  fileSize: number;
  /** Inclusive start of the segment whose matches should be emitted. */
  segmentStart: number;
  /** Exclusive end of the segment whose matches should be emitted. */
  segmentEnd: number;
}

interface ParsedHit {
  byteStart: number;
  byteEnd: number;
  redactionByteStart: number;
  redactionByteEnd: number;
  category: ExposureCategory;
  pattern: string;
}

function isTerminator(byte: number | undefined): boolean {
  return byte === undefined || TERMINATORS.has(byte);
}

function findTokenEnd(text: string, start: number, reachesEof: boolean): number | null {
  let end = start;
  while (end < text.length && !isTerminator(text.charCodeAt(end)) && end - start <= MAX_TOKEN_BYTES) {
    end += 1;
  }
  if (end - start > MAX_TOKEN_BYTES) return null;
  if (end - start === 0) return null;
  if (end - start >= MAX_TOKEN_BYTES && !isTerminator(text.charCodeAt(end))) return null;
  // Reaching the end of a look-ahead window is not the end of the token.
  if (end === text.length && !reachesEof) return null;
  return end;
}

function skipWhitespace(text: string, index: number): number {
  let cursor = index;
  while (cursor < text.length && /\s/.test(text[cursor]!)) cursor += 1;
  return cursor;
}

function pushHit(
  output: ParsedHit[],
  absoluteStart: number,
  absoluteEnd: number,
  category: ExposureCategory,
  pattern: string,
  options: DetectWindowOptions,
  redactionByteStart = absoluteStart,
  redactionByteEnd = absoluteEnd,
): void {
  if (absoluteStart < options.segmentStart || absoluteStart >= options.segmentEnd) return;
  if (absoluteStart < options.baseOffset || absoluteEnd > options.baseOffset + options.fileSize) return;
  if (absoluteEnd <= absoluteStart || redactionByteEnd <= redactionByteStart) return;
  output.push({
    byteStart: absoluteStart,
    byteEnd: absoluteEnd,
    redactionByteStart,
    redactionByteEnd,
    category,
    pattern,
  });
}

function parseSourceMapReference(
  text: string,
  matchIndex: number,
  matchLength: number,
  baseOffset: number,
  output: ParsedHit[],
  options: DetectWindowOptions,
  reachesEof: boolean,
): void {
  let cursor = skipWhitespace(text, matchIndex + matchLength);
  if (text[cursor] !== "=") return;
  cursor = skipWhitespace(text, cursor + 1);
  let valueStart = cursor;
  let valueEnd: number | null;
  const quote = text[cursor];
  if (quote === '"' || quote === "'") {
    valueStart += 1;
    valueEnd = text.indexOf(quote, valueStart);
    if (valueEnd < 0) valueEnd = null;
  } else {
    valueEnd = findTokenEnd(text, valueStart, reachesEof);
  }
  if (valueEnd === null || valueEnd <= valueStart) return;
  const value = text.slice(valueStart, valueEnd);
  if (!value.toLowerCase().endsWith(".map")) return;
  pushHit(
    output,
    baseOffset + valueStart,
    baseOffset + valueEnd,
    "debug-map",
    "sourceMappingURL",
    options,
    baseOffset + matchIndex,
    baseOffset + valueEnd,
  );
}

function parseSourceContent(
  text: string,
  matchIndex: number,
  matchLength: number,
  baseOffset: number,
  output: ParsedHit[],
  options: DetectWindowOptions,
): void {
  let cursor = skipWhitespace(text, matchIndex + matchLength);
  if (text[cursor] !== ":") return;
  cursor = skipWhitespace(text, cursor + 1);
  if (text[cursor] !== "[") return;
  const end = cursor + 1;
  pushHit(output, baseOffset + matchIndex, baseOffset + end, "source-content", "sourcesContent", options);
}

function parseWholeToken(
  text: string,
  matchIndex: number,
  baseOffset: number,
  category: ExposureCategory,
  pattern: string,
  output: ParsedHit[],
  options: DetectWindowOptions,
  reachesEof: boolean,
): void {
  const end = findTokenEnd(text, matchIndex, reachesEof);
  if (end === null) return;
  pushHit(output, baseOffset + matchIndex, baseOffset + end, category, pattern, options);
}

function hostFromUrlToken(token: string): string {
  const scheme = token.indexOf("://");
  if (scheme < 0) return "";
  let authority = token.slice(scheme + 3);
  const slash = authority.search(/[/?#]/);
  if (slash >= 0) authority = authority.slice(0, slash);
  const at = authority.lastIndexOf("@");
  if (at >= 0) authority = authority.slice(at + 1);
  if (authority.startsWith("[")) {
    const close = authority.indexOf("]");
    return (close >= 0 ? authority.slice(0, close + 1) : authority).toLowerCase();
  }
  return authority.split(":")[0]!.toLowerCase();
}

function isInternalHost(host: string): boolean {
  if (!host) return false;
  if (host === "localhost" || host === "internal") return true;
  if (host === "0.0.0.0" || host === "[::1]" || host === "::1") return true;
  if (/^127(?:\.\d{1,3}){3}$/.test(host)) return true;
  return host.endsWith(".internal") || host.endsWith(".local");
}

function parseUrlAnchor(
  text: string,
  matchIndex: number,
  baseOffset: number,
  output: ParsedHit[],
  options: DetectWindowOptions,
  reachesEof: boolean,
): void {
  const end = findTokenEnd(text, matchIndex, reachesEof);
  if (end === null) return;
  const token = text.slice(matchIndex, end);
  const host = hostFromUrlToken(token);
  if (!isInternalHost(host)) return;
  pushHit(output, baseOffset + matchIndex, baseOffset + end, "internal-preview", "internal-url", options);
}

function parseAbsolutePath(
  text: string,
  matchIndex: number,
  baseOffset: number,
  output: ParsedHit[],
  options: DetectWindowOptions,
  reachesEof: boolean,
): void {
  const previous = matchIndex > 0 ? text.charCodeAt(matchIndex - 1) : undefined;
  if (
    previous !== undefined &&
    ((previous >= 0x30 && previous <= 0x39) ||
      (previous >= 0x41 && previous <= 0x5a) ||
      (previous >= 0x61 && previous <= 0x7a) ||
      previous === 0x5f ||
      previous === 0x2e ||
      previous === 0x2d)
  ) {
    return;
  }
  parseWholeToken(
    text,
    matchIndex,
    baseOffset,
    "internal-path",
    "absolute-workspace-path",
    output,
    options,
    reachesEof,
  );
}

type AnchorKind =
  | "source-map"
  | "source-content"
  | "preview-scheme"
  | "preview-token"
  | "bundler"
  | "file-url"
  | "build-token"
  | "preview-route"
  | "absolute-path"
  | "url"
  | "internal-host";

interface LiteralAnchor {
  needle: string;
  kind: AnchorKind;
}

const LITERAL_ANCHORS: readonly LiteralAnchor[] = [
  { needle: "sourcemappingurl", kind: "source-map" },
  { needle: '"sourcescontent"', kind: "source-content" },
  { needle: "internal-preview://", kind: "preview-scheme" },
  { needle: "__internal_preview__", kind: "preview-token" },
  { needle: "webpack://", kind: "bundler" },
  { needle: "vite://", kind: "bundler" },
  { needle: "rollup://", kind: "bundler" },
  { needle: "esbuild://", kind: "bundler" },
  { needle: "file:///", kind: "file-url" },
  { needle: "__build_root__", kind: "build-token" },
  { needle: "__build_path__", kind: "build-token" },
  { needle: "__internal_config__", kind: "build-token" },
  { needle: "/__internal__/", kind: "preview-route" },
  { needle: "/__preview__/", kind: "preview-route" },
  { needle: "/_internal-preview/", kind: "preview-route" },
  { needle: "/home/", kind: "absolute-path" },
  { needle: "/users/", kind: "absolute-path" },
  { needle: "/workspace/", kind: "absolute-path" },
  { needle: "/workspaces/", kind: "absolute-path" },
  { needle: "/builds/", kind: "absolute-path" },
  { needle: "/private/", kind: "absolute-path" },
  { needle: "/var/folders/", kind: "absolute-path" },
  { needle: "/tmp/", kind: "absolute-path" },
  { needle: "http://", kind: "url" },
  { needle: "https://", kind: "url" },
  { needle: "ws://", kind: "url" },
  { needle: "wss://", kind: "url" },
  { needle: ".internal", kind: "internal-host" },
  { needle: ".local", kind: "internal-host" },
];

interface LocatedAnchor {
  index: number;
  needle: string;
  kind: AnchorKind;
}

interface LocatedAnchor {
  index: number;
  needle: string;
  kind: AnchorKind;
}

type CompoundSearch = "source-map" | "source-content" | "scheme" | "double-underscore" | "slash" | "dot";

const SEARCH_KEYS: ReadonlyArray<{ needle: string; kind: CompoundSearch }> = [
  { needle: "sourcemappingurl", kind: "source-map" },
  { needle: '"sourcescontent"', kind: "source-content" },
  { needle: "://", kind: "scheme" },
  { needle: "__", kind: "double-underscore" },
  { needle: "/", kind: "slash" },
  { needle: ".", kind: "dot" },
];

function locateAnchors(lowerText: string): LocatedAnchor[] {
  const anchors: LocatedAnchor[] = [];
  for (const search of SEARCH_KEYS) {
    let index = lowerText.indexOf(search.needle);
    while (index >= 0) {
      if (search.kind === "source-map" || search.kind === "source-content") {
        anchors.push({ index, needle: search.needle, kind: search.kind });
      } else if (search.kind === "scheme") {
        let start = index;
        while (start > 0) {
          const code = lowerText.charCodeAt(start - 1);
          const isScheme =
            (code >= 0x61 && code <= 0x7a) ||
            (code >= 0x30 && code <= 0x39) ||
            code === 0x2b ||
            code === 0x2d ||
            code === 0x2e;
          if (!isScheme) break;
          start -= 1;
        }
        const scheme = lowerText.slice(start, index);
        if (scheme === "internal-preview") {
          anchors.push({ index: start, needle: "internal-preview://", kind: "preview-scheme" });
        } else if (scheme === "webpack" || scheme === "vite" || scheme === "rollup" || scheme === "esbuild") {
          anchors.push({ index: start, needle: `${scheme}://`, kind: "bundler" });
        } else if (scheme === "file") {
          anchors.push({ index: start, needle: "file:///", kind: "file-url" });
        } else if (scheme === "http" || scheme === "https" || scheme === "ws" || scheme === "wss") {
          anchors.push({ index: start, needle: `${scheme}://`, kind: "url" });
        }
      } else if (search.kind === "double-underscore") {
        if (lowerText.startsWith("__internal_preview__", index)) {
          anchors.push({ index, needle: "__internal_preview__", kind: "preview-token" });
        } else if (lowerText.startsWith("__build_root__", index)) {
          anchors.push({ index, needle: "__build_root__", kind: "build-token" });
        } else if (lowerText.startsWith("__build_path__", index)) {
          anchors.push({ index, needle: "__build_path__", kind: "build-token" });
        } else if (lowerText.startsWith("__internal_config__", index)) {
          anchors.push({ index, needle: "__internal_config__", kind: "build-token" });
        }
      } else if (search.kind === "slash") {
        if (lowerText.startsWith("/__internal__/", index)) {
          anchors.push({ index, needle: "/__internal__/", kind: "preview-route" });
        } else if (lowerText.startsWith("/__preview__/", index)) {
          anchors.push({ index, needle: "/__preview__/", kind: "preview-route" });
        } else if (lowerText.startsWith("/_internal-preview/", index)) {
          anchors.push({ index, needle: "/_internal-preview/", kind: "preview-route" });
        } else if (
          lowerText.startsWith("/home/", index) ||
          lowerText.startsWith("/users/", index) ||
          lowerText.startsWith("/workspace/", index) ||
          lowerText.startsWith("/workspaces/", index) ||
          lowerText.startsWith("/builds/", index) ||
          lowerText.startsWith("/private/", index) ||
          lowerText.startsWith("/var/folders/", index) ||
          lowerText.startsWith("/tmp/", index)
        ) {
          anchors.push({ index, needle: "/", kind: "absolute-path" });
        }
      } else if (search.kind === "dot") {
        if (lowerText.startsWith(".internal", index)) {
          anchors.push({ index, needle: ".internal", kind: "internal-host" });
        } else if (lowerText.startsWith(".local", index)) {
          anchors.push({ index, needle: ".local", kind: "internal-host" });
        }
      }
      index = lowerText.indexOf(search.needle, index + search.needle.length);
    }
  }
  anchors.sort((left, right) => left.index - right.index || right.needle.length - left.needle.length);
  return anchors;
}

function hostnameStart(text: string, dotIndex: number): number {
  let start = dotIndex;
  while (start > 0) {
    const code = text.charCodeAt(start - 1);
    const isLabel =
      (code >= 0x30 && code <= 0x39) ||
      (code >= 0x41 && code <= 0x5a) ||
      (code >= 0x61 && code <= 0x7a) ||
      code === 0x2e ||
      code === 0x2d;
    if (!isLabel) break;
    start -= 1;
  }
  if (start > 0) {
    const previous = text.charCodeAt(start - 1);
    const isWord =
      (previous >= 0x30 && previous <= 0x39) ||
      (previous >= 0x41 && previous <= 0x5a) ||
      (previous >= 0x61 && previous <= 0x7a) ||
      previous === 0x5f ||
      previous === 0x2e ||
      previous === 0x2d;
    if (isWord) return -1;
  }
  return start;
}

function scanText(
  buffer: Buffer,
  baseOffset: number,
  options: DetectWindowOptions,
): ParsedHit[] {
  const text = buffer.toString("latin1");
  const reachesEof = baseOffset + buffer.length >= options.fileSize;
  const anchors = locateAnchors(text.toLowerCase());
  if (anchors.length === 0) return [];
  const hits: ParsedHit[] = [];
  for (const anchor of anchors) {
    switch (anchor.kind) {
      case "source-map":
        parseSourceMapReference(text, anchor.index, anchor.needle.length, baseOffset, hits, options, reachesEof);
        break;
      case "source-content":
        parseSourceContent(text, anchor.index, anchor.needle.length, baseOffset, hits, options);
        break;
      case "preview-scheme":
        parseWholeToken(text, anchor.index, baseOffset, "internal-preview", "internal-preview-scheme", hits, options, reachesEof);
        break;
      case "preview-token":
        parseWholeToken(text, anchor.index, baseOffset, "internal-preview", "internal-preview-token", hits, options, reachesEof);
        break;
      case "bundler":
        parseWholeToken(text, anchor.index, baseOffset, "internal-path", "bundler-source-url", hits, options, reachesEof);
        break;
      case "file-url":
        parseWholeToken(text, anchor.index, baseOffset, "internal-path", "file-url", hits, options, reachesEof);
        break;
      case "build-token":
        parseWholeToken(text, anchor.index, baseOffset, "internal-path", "build-root-token", hits, options, reachesEof);
        break;
      case "preview-route":
        parseWholeToken(text, anchor.index, baseOffset, "internal-preview", "internal-preview-route", hits, options, reachesEof);
        break;
      case "absolute-path":
        parseAbsolutePath(text, anchor.index, baseOffset, hits, options, reachesEof);
        break;
      case "url":
        parseUrlAnchor(text, anchor.index, baseOffset, hits, options, reachesEof);
        break;
      case "internal-host": {
        const start = hostnameStart(text, anchor.index);
        if (start >= 0) {
          parseUrlAnchor(text, start, baseOffset, hits, options, reachesEof);
        }
        break;
      }
    }
  }
  return hits;
}

function deduplicateAndResolveOverlaps(
  hits: ParsedHit[],
  buffer: Buffer,
  baseOffset: number,
  resource: string,
): DetectedExposure[] {
  const byExactSpan = new Map<string, ParsedHit>();
  for (const hit of hits) {
    const key = `${hit.category}\0${hit.byteStart}\0${hit.byteEnd}`;
    const existing = byExactSpan.get(key);
    if (!existing || hit.pattern.localeCompare(existing.pattern) < 0) byExactSpan.set(key, hit);
  }
  const unique = [...byExactSpan.values()];
  const synthetic = unique.filter((hit) => hit.pattern === "map-resource");
  const ordinary = unique
    .filter((hit) => hit.pattern !== "map-resource")
    .sort((left, right) => {
      if (left.byteStart !== right.byteStart) return left.byteStart - right.byteStart;
      if (left.byteEnd !== right.byteEnd) return right.byteEnd - left.byteEnd;
      return PRIORITY[right.category] - PRIORITY[left.category] || left.category.localeCompare(right.category);
    });
  const accepted: ParsedHit[] = [];
  for (const hit of ordinary) {
    if (accepted.some((other) => hit.byteStart < other.byteEnd && other.byteStart < hit.byteEnd)) continue;
    accepted.push(hit);
  }
  return [...synthetic, ...accepted]
    .sort(
      (left, right) =>
        left.byteStart - right.byteStart ||
        left.byteEnd - right.byteEnd ||
        left.category.localeCompare(right.category) ||
        left.pattern.localeCompare(right.pattern),
    )
    .map((hit) => ({
      ...hit,
      value:
        hit.pattern === "map-resource"
          ? resource
          : buffer
              .subarray(
                hit.byteStart - baseOffset,
                Math.min(hit.byteEnd - baseOffset, hit.byteStart - baseOffset + 512),
              )
              .toString("latin1"),
    }));
}

export function detectExposures(buffer: Buffer, options: DetectWindowOptions): DetectedExposure[] {
  const hits: ParsedHit[] = [];
  if (options.resourceKind === "debug-map" && options.segmentStart === 0) {
    hits.push({
      byteStart: 0,
      byteEnd: options.fileSize,
      redactionByteStart: 0,
      redactionByteEnd: options.fileSize,
      category: "debug-map",
      pattern: "map-resource",
    });
  }
  if (buffer.length > 0) {
    hits.push(...scanText(buffer, options.baseOffset, options));
  }
  return deduplicateAndResolveOverlaps(hits, buffer, options.baseOffset, options.resource);
}
