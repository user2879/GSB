import { readFile } from "node:fs/promises";

function globToRegExp(pattern) {
  let source = "^";
  for (let index = 0; index < pattern.length; index += 1) {
    const char = pattern[index];
    if (char === "*") {
      if (pattern[index + 1] === "*") {
        source += ".*";
        index += 1;
      } else {
        source += "[^/]*";
      }
    } else if (char === "?") {
      source += "[^/]";
    } else {
      source += char.replace(/[\\^$.*+?()[\]{}|]/g, "\\$&");
    }
  }
  return new RegExp(`${source}$`);
}

export async function loadScope(root) {
  const scopePath = new URL("../../config/release-scope.json", import.meta.url);
  const raw = await readFile(scopePath, "utf8");
  const scope = JSON.parse(raw);
  scope.buildRoot = root;
  scope.internalAddressPrefixes = scope.internalAddressPrefixes.map((prefix) =>
    prefix.replaceAll("{{BUILD_ROOT}}", root.replaceAll("\\", "/")),
  );
  scope.publicMatchers = scope.publicPatterns.map(globToRegExp);
  scope.internalMatchers = scope.internalPatterns.map(globToRegExp);
  scope.debugMatchers = scope.debugArtifacts.map(globToRegExp);
  scope.forbiddenTokens = [
    root,
    ...scope.internalAddressPrefixes,
    "https://preview.internal.example",
  ]
    .map((token) => token.replaceAll("\\", "/"))
    .filter((token, index, tokens) => token && tokens.indexOf(token) === index)
    .sort((left, right) => right.length - left.length);
  return scope;
}

export function isPublicResource(scope, resourcePath) {
  return scope.publicMatchers.some((matcher) => matcher.test(resourcePath));
}

export function isInternalResource(scope, resourcePath) {
  return scope.internalMatchers.some((matcher) => matcher.test(resourcePath));
}

export function isDebugArtifact(scope, resourcePath) {
  return scope.debugMatchers.some((matcher) => matcher.test(resourcePath));
}

export function containsForbidden(text, scope) {
  if (typeof text !== "string" || text.length === 0) {
    return false;
  }
  const normalized = text.replaceAll("\\", "/");
  return scope.forbiddenTokens.some((token) => normalized.includes(token));
}

export function countForbidden(text, scope) {
  if (typeof text !== "string" || text.length === 0) {
    return 0;
  }
  const normalized = text.replaceAll("\\", "/");
  return scope.forbiddenTokens.reduce((count, token) => {
    let cursor = 0;
    let hits = 0;
    while ((cursor = normalized.indexOf(token, cursor)) !== -1) {
      hits += 1;
      cursor += token.length;
    }
    return count + hits;
  }, 0);
}

export function fallbackForValue(scope, value) {
  if (typeof value !== "string") {
    return null;
  }
  const normalized = value.replaceAll("\\", "/");
  let pathname = normalized;
  let hash = "";
  try {
    const parsed = new URL(normalized, "https://public.invalid/");
    pathname = parsed.pathname;
    hash = parsed.hash;
  } catch {
    const hashIndex = normalized.indexOf("#");
    if (hashIndex >= 0) {
      pathname = normalized.slice(0, hashIndex);
      hash = normalized.slice(hashIndex);
    }
  }

  for (const [internalPath, fallback] of Object.entries(scope.fallbacks ?? {})) {
    if (pathname === internalPath || normalized.startsWith(internalPath)) {
      return fallback;
    }
  }

  if (containsForbidden(normalized, scope)) {
    return "/configuration.html#calibration";
  }

  if (normalized.startsWith("/")) {
    return `${normalized}${hash && !normalized.includes("#") ? hash : ""}`;
  }
  return null;
}

export function sanitizeText(text, scope) {
  if (typeof text !== "string" || text.length === 0) {
    return text;
  }
  if (!containsForbidden(text, scope)) {
    return text;
  }
  let output = text.replaceAll("\\", "/");
  const fallbackEntries = Object.entries(scope.fallbacks ?? {}).sort(
    ([left], [right]) => right.length - left.length,
  );

  for (const [internalPath, fallback] of fallbackEntries) {
    const escaped = internalPath.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
    output = output.replace(new RegExp(`${escaped}(?:#[^\\s\"'<>)]*)?`, "g"), fallback);
  }

  output = output.replace(
    /\/internal\/[A-Za-z0-9._~!$&'()*+,;=:@%/-]*/g,
    "/configuration.html#calibration",
  );

  for (const prefix of [...scope.internalAddressPrefixes]
    .filter((item) => item !== "/internal/" && item !== "https://preview.internal.example/")
    .sort((left, right) => right.length - left.length)) {
    const escaped = prefix.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
    output = output.replace(new RegExp(escaped, "g"), "/");
  }

  output = output.replaceAll(scope.buildRoot, "/");
  output = output.replace(
    /https:\/\/preview\.internal\.example\/[A-Za-z0-9._~!$&'()*+,;=:@%/-]*/g,
    "/configuration.html#calibration",
  );
  output = output.replaceAll("https://preview.internal.example", "/configuration.html#calibration");
  return output;
}
