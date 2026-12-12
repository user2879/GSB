import path from "node:path";
import { createHash } from "node:crypto";
import type {
  Declaration,
  DeclarationEntry,
  DetectedExposure,
  ResourceKind,
  ScopeTag,
} from "./types.js";

export const DEFAULT_CHUNK_SIZE = 256 * 1024;
export const DEFAULT_OVERLAP_BYTES = 32 * 1024;
export const MAX_TOKEN_BYTES = 32 * 1024;

export function normalizeResourcePath(input: string): string {
  const slashed = input.replaceAll("\\", "/").replace(/^\.\/+/, "").replace(/^\/+/, "");
  const normalized = path.posix.normalize(slashed);
  if (normalized === "." || normalized === "" || normalized === ".." || normalized.startsWith("../")) {
    throw new Error(`Unsafe or empty resource path: ${input}`);
  }
  return normalized;
}

export function classifyResourceKind(resource: string): ResourceKind {
  const lower = resource.toLowerCase();
  const base = path.posix.basename(lower);
  if (lower.endsWith(".map")) return "debug-map";
  if (lower.endsWith(".html") || lower.endsWith(".htm")) return "page";
  if (lower.endsWith(".css")) return "style";
  if (lower.endsWith(".js") || lower.endsWith(".mjs") || lower.endsWith(".cjs")) return "script";
  if (
    base === "manifest.json" ||
    base.endsWith(".manifest.json") ||
    base === "asset-manifest.json" ||
    base === "build-manifest.json" ||
    base === "meta.json"
  ) {
    return "build-manifest";
  }
  if (/\.(?:png|jpe?g|gif|webp|avif|svg|ico|woff2?|ttf|otf|pdf|txt|bin|wasm)$/i.test(lower)) {
    return "original";
  }
  return "other";
}

export function globToRegExp(glob: string): RegExp {
  const normalized = normalizeResourcePath(glob);
  let source = "^";
  for (let i = 0; i < normalized.length; i += 1) {
    const char = normalized[i]!;
    if (char === "*") {
      if (normalized[i + 1] === "*") {
        i += 1;
        if (normalized[i + 1] === "/") {
          i += 1;
          source += "(?:.*/)?";
        } else {
          source += ".*";
        }
      } else {
        source += "[^/]*";
      }
    } else if (char === "?") {
      source += "[^/]";
    } else {
      source += char.replace(/[\\^$.*+?()[\]{}|]/g, "\\$&");
    }
  }
  source += "$";
  return new RegExp(source);
}

const globCache = new Map<string, RegExp>();

export function resourceMatches(pattern: string, resource: string): boolean {
  if (!pattern.includes("*") && !pattern.includes("?")) return pattern === resource;
  let regex = globCache.get(pattern);
  if (!regex) {
    regex = globToRegExp(pattern);
    globCache.set(pattern, regex);
  }
  return regex.test(resource);
}

function declarationScore(entry: DeclarationEntry): number {
  const wildcardCount = (entry.resource.match(/[*?]/g) ?? []).length;
  return (wildcardCount === 0 ? 1_000_000 : 0) + entry.resource.length * 10 - wildcardCount;
}

export function bestDeclarationEntry(
  resource: string,
  declaration: Declaration | undefined,
): DeclarationEntry | undefined {
  if (!declaration) return undefined;
  let best: DeclarationEntry | undefined;
  for (const entry of declaration.entries) {
    if (!resourceMatches(entry.resource, resource)) continue;
    if (!best || declarationScore(entry) > declarationScore(best)) best = entry;
  }
  return best;
}

export function scopeForResource(resource: string, declaration: Declaration | undefined): ScopeTag {
  return bestDeclarationEntry(resource, declaration)?.scope ?? "undeclared";
}

export function exposureId(exposure: Pick<DetectedExposure, "byteStart" | "byteEnd" | "category"> & {
  resource: string;
}): string {
  const identity = `${exposure.resource}\0${exposure.category}\0${exposure.byteStart}\0${exposure.byteEnd}`;
  return createHash("sha256").update(identity).digest("hex").slice(0, 20);
}

export function parsePositiveInteger(value: string | undefined, fallback: number, label: string): number {
  if (value === undefined) return fallback;
  const parsed = Number(value);
  if (!Number.isSafeInteger(parsed) || parsed <= 0) {
    throw new Error(`${label} must be a positive integer, got: ${value}`);
  }
  return parsed;
}

export function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KiB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MiB`;
}

export function bytesToMiB(bytes: number): number {
  return bytes / (1024 * 1024);
}

export function peakRssMiB(): number {
  return process.resourceUsage().maxRSS / 1024;
}

export function sortedObject<T extends Record<string, unknown>>(value: T): T {
  return Object.fromEntries(
    Object.entries(value).sort(([left], [right]) => left.localeCompare(right)),
  ) as T;
}

export function isSubpath(parent: string, child: string): boolean {
  const relative = path.relative(parent, child);
  return relative === "" || (!relative.startsWith("..") && !path.isAbsolute(relative));
}

export function assertSafeOutputPath(output: string, inputRoots: string[]): void {
  const resolved = path.resolve(output);
  for (const input of inputRoots) {
    const inputResolved = path.resolve(input);
    if (isSubpath(inputResolved, resolved)) {
      throw new Error(`Output path must not be inside an input tree: ${output}`);
    }
  }
  if (resolved === path.parse(resolved).root) {
    throw new Error(`Refusing to use filesystem root as output: ${output}`);
  }
}
