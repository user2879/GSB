import fs from "node:fs/promises";
import path from "node:path";
import type { Declaration, DeclarationEntry, ResourceKind } from "./types.js";
import { classifyResourceKind, normalizeResourcePath, resourceMatches } from "./util.js";

const RESOURCE_KINDS = new Set<ResourceKind>([
  "page",
  "style",
  "script",
  "debug-map",
  "build-manifest",
  "original",
  "other",
]);

interface RawEntry {
  resource: string;
  scope: string;
  kind?: string | undefined;
  owner?: string | undefined;
  sourceLine: number;
}

function normalizeOwner(value: string | undefined | null): string | null {
  if (value === undefined || value === null) return null;
  const trimmed = value.trim();
  if (!trimmed || trimmed === "-" || trimmed.toLowerCase() === "none") return null;
  return trimmed;
}

function normalizeKind(value: string | undefined, resource: string): ResourceKind {
  const normalized = value?.trim().toLowerCase().replaceAll("_", "-");
  if (normalized && RESOURCE_KINDS.has(normalized as ResourceKind)) {
    return normalized as ResourceKind;
  }
  return classifyResourceKind(resource);
}

function makeEntry(raw: RawEntry): DeclarationEntry {
  const scope = raw.scope.trim().toLowerCase();
  if (scope !== "public" && scope !== "internal") {
    throw new Error(`Declaration line ${raw.sourceLine}: scope must be public or internal`);
  }
  const resource = normalizeResourcePath(raw.resource);
  return {
    resource,
    scope,
    kind: normalizeKind(raw.kind, resource),
    owner: normalizeOwner(raw.owner),
    sourceLine: raw.sourceLine,
    order: raw.sourceLine,
  };
}

function tokenize(line: string): string[] {
  const tokens: string[] = [];
  const regex = /"([^"]*)"|'([^']*)'|(\S+)/g;
  for (const match of line.matchAll(regex)) {
    tokens.push(match[1] ?? match[2] ?? match[3] ?? "");
  }
  return tokens;
}

function parseKeyValues(tokens: string[]): { values: Map<string, string>; leftovers: string[] } {
  const values = new Map<string, string>();
  const leftovers: string[] = [];
  for (const token of tokens) {
    const equals = token.indexOf("=");
    if (equals > 0) {
      const key = token.slice(0, equals).trim().toLowerCase();
      const value = token.slice(equals + 1).trim();
      values.set(key, value);
    } else {
      leftovers.push(token);
    }
  }
  return { values, leftovers };
}

function parseDelimitedObject(input: unknown, line: number): RawEntry | undefined {
  if (typeof input !== "object" || input === null || Array.isArray(input)) return undefined;
  const record = input as Record<string, unknown>;
  const resource = record.resource ?? record.path ?? record.glob;
  const scope = record.scope ?? record.visibility;
  if (typeof resource !== "string" || typeof scope !== "string") return undefined;
  return {
    resource,
    scope,
    kind: typeof record.kind === "string" ? record.kind : undefined,
    owner: typeof record.owner === "string" ? record.owner : undefined,
    sourceLine: typeof record.line === "number" ? record.line : line,
  };
}

function parseText(text: string): RawEntry[] {
  const rawEntries: RawEntry[] = [];
  let sectionScope: string | undefined;
  let yamlEntry: RawEntry | undefined;

  const flushYaml = (): void => {
    if (yamlEntry) rawEntries.push(yamlEntry);
    yamlEntry = undefined;
  };

  const lines = text.replace(/^\uFEFF/, "").split(/\r?\n/);
  for (let index = 0; index < lines.length; index += 1) {
    const lineNumber = index + 1;
    const rawLine = lines[index]!;
    const trimmed = rawLine.trim();
    if (!trimmed || trimmed.startsWith("#") || trimmed.startsWith("//")) continue;

    const section = trimmed.match(/^\[(public|internal)\]$/i);
    if (section) {
      flushYaml();
      sectionScope = section[1]!.toLowerCase();
      continue;
    }

    if (/^-\s+/.test(trimmed) && /(?:resource|path|glob)\s*:/i.test(trimmed)) {
      flushYaml();
      const body = trimmed.replace(/^-\s+/, "");
      const colon = body.indexOf(":");
      if (colon <= 0) throw new Error(`Declaration line ${lineNumber}: malformed YAML entry`);
      const key = body.slice(0, colon).trim().toLowerCase();
      const value = body.slice(colon + 1).trim();
      yamlEntry = {
        resource: value,
        scope: sectionScope ?? "",
        sourceLine: lineNumber,
      };
      if (key === "path" || key === "glob") yamlEntry.resource = value;
      continue;
    }

    if (yamlEntry && /^(resource|path|glob|scope|kind|owner)\s*:/i.test(trimmed)) {
      const colon = trimmed.indexOf(":");
      const key = trimmed.slice(0, colon).trim().toLowerCase();
      const value = trimmed.slice(colon + 1).trim();
      if (key === "resource" || key === "path" || key === "glob") yamlEntry.resource = value;
      else if (key === "scope") yamlEntry.scope = value;
      else if (key === "kind") yamlEntry.kind = value;
      else if (key === "owner") yamlEntry.owner = value;
      continue;
    }
    flushYaml();

    if (/^(?:resource|path|glob|scope|kind|owner)\s*=/i.test(trimmed)) {
      const parsed = parseKeyValues(tokenize(trimmed));
      const resource = parsed.values.get("resource") ?? parsed.values.get("path") ?? parsed.values.get("glob");
      const scope = parsed.values.get("scope");
      if (!resource || !scope) {
        throw new Error(`Declaration line ${lineNumber}: resource= and scope= are required`);
      }
      rawEntries.push({
        resource,
        scope,
        kind: parsed.values.get("kind"),
        owner: parsed.values.get("owner"),
        sourceLine: lineNumber,
      });
      continue;
    }

    const colonPrefix = trimmed.match(/^(public|internal):(.+)$/i);
    if (colonPrefix) {
      const parsed = parseKeyValues(tokenize(colonPrefix[2]!));
      const resourceToken = parsed.leftovers[0];
      const resource = parsed.values.get("resource") ?? resourceToken;
      if (!resource) throw new Error(`Declaration line ${lineNumber}: missing resource`);
      rawEntries.push({
        resource,
        scope: colonPrefix[1]!,
        kind: parsed.values.get("kind"),
        owner: parsed.values.get("owner"),
        sourceLine: lineNumber,
      });
      continue;
    }

    const tokens = tokenize(trimmed);
    const parsed = parseKeyValues(tokens);
    if (parsed.values.size > 0) {
      const scope = parsed.values.get("scope") ?? sectionScope;
      const resource =
        parsed.values.get("resource") ??
        parsed.values.get("path") ??
        parsed.values.get("glob") ??
        parsed.leftovers[0];
      if (!scope || !resource) {
        throw new Error(`Declaration line ${lineNumber}: scope and resource are required`);
      }
      rawEntries.push({
        resource,
        scope,
        kind: parsed.values.get("kind"),
        owner: parsed.values.get("owner"),
        sourceLine: lineNumber,
      });
      continue;
    }

    const scope = sectionScope ?? tokens[0]?.toLowerCase();
    if (scope !== "public" && scope !== "internal") {
      throw new Error(
        `Declaration line ${lineNumber}: expected "[public]" section, "public ...", "internal ...", or key=value fields`,
      );
    }
    const remaining = sectionScope ? tokens : tokens.slice(1);
    if (remaining.length === 0) throw new Error(`Declaration line ${lineNumber}: missing resource`);
    let resource: string | undefined;
    let kind: string | undefined;
    let owner: string | undefined;
    for (const token of remaining) {
      if (RESOURCE_KINDS.has(token.toLowerCase() as ResourceKind)) {
        kind = token;
      } else if (token.includes("/") || token.includes(".") || token.includes("*") || token.includes("?")) {
        resource = token;
      } else {
        owner = token;
      }
    }
    if (!resource) throw new Error(`Declaration line ${lineNumber}: missing resource path`);
    rawEntries.push({ resource, scope, kind, owner, sourceLine: lineNumber });
  }
  flushYaml();
  return rawEntries;
}

export async function parseDeclarationFile(filePath: string): Promise<Declaration> {
  const text = await fs.readFile(filePath, "utf8");
  const resolvedPath = path.resolve(filePath);
  const trimmed = text.trim();
  let rawEntries: RawEntry[];

  const looksLikeSectionText = /^\[(?:public|internal)\]\s*$/im.test(trimmed);
  if (!looksLikeSectionText && (trimmed.startsWith("{") || trimmed.startsWith("["))) {
    let parsed: unknown;
    try {
      parsed = JSON.parse(trimmed);
    } catch (error) {
      throw new Error(`Invalid JSON declaration ${filePath}: ${(error as Error).message}`);
    }
    const records = Array.isArray(parsed)
      ? parsed
      : typeof parsed === "object" && parsed !== null && Array.isArray((parsed as { entries?: unknown }).entries)
        ? (parsed as { entries: unknown[] }).entries
        : [];
    rawEntries = records
      .map((record, index) => parseDelimitedObject(record, index + 1))
      .filter((record): record is RawEntry => record !== undefined);
    if (rawEntries.length === 0) {
      throw new Error(`JSON declaration ${filePath} contains no valid entries`);
    }
  } else {
    rawEntries = parseText(text);
  }

  if (rawEntries.length === 0) throw new Error(`Declaration ${filePath} contains no entries`);
  const entries = rawEntries.map(makeEntry);
  return {
    path: resolvedPath,
    entries,
    unmatchedEntries: [],
  };
}

export function markUnmatchedEntries(declaration: Declaration, resources: Iterable<string>): void {
  const present = [...resources];
  declaration.unmatchedEntries = declaration.entries
    .filter((entry) => !present.some((resource) => resourceMatches(entry.resource, resource)))
    .map((entry) => entry.resource);
}
