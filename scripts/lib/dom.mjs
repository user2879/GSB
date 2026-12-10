import { parse, serialize } from "parse5";
import {
  containsForbidden,
  fallbackForValue,
  isInternalResource,
  sanitizeText,
} from "./paths.mjs";

const HTML_NAMESPACE = "http://www.w3.org/1999/xhtml";

export function isElement(node) {
  return Boolean(node && node.nodeName && node.tagName && node.namespaceURI === HTML_NAMESPACE);
}

export function attr(node, name) {
  return node?.attrs?.find((item) => item.name === name)?.value;
}

export function hasAttr(node, name) {
  return Boolean(node?.attrs?.some((item) => item.name === name));
}

export function setAttr(node, name, value) {
  const existing = node.attrs?.find((item) => item.name === name);
  if (existing) {
    existing.value = String(value);
    return;
  }
  if (!node.attrs) {
    node.attrs = [];
  }
  node.attrs.push({ name, value: String(value) });
}

export function removeAttr(node, name) {
  if (node?.attrs) {
    node.attrs = node.attrs.filter((item) => item.name !== name);
  }
}

export function textContent(node) {
  if (!node) {
    return "";
  }
  if (node.nodeName === "#text") {
    return node.value ?? "";
  }
  if (!node.childNodes) {
    return "";
  }
  return node.childNodes.map(textContent).join("");
}

export function normalizeText(value) {
  return String(value ?? "").replace(/\s+/g, " ").trim();
}

export function walk(node, visitor, parent = null) {
  visitor(node, parent);
  for (const child of node?.childNodes ?? []) {
    walk(child, visitor, node);
  }
}

export function findElements(root, predicate) {
  const result = [];
  walk(root, (node) => {
    if (isElement(node) && predicate(node)) {
      result.push(node);
    }
  });
  return result;
}

function removeNode(parent, node) {
  if (!parent?.childNodes) {
    return;
  }
  const index = parent.childNodes.indexOf(node);
  if (index >= 0) {
    parent.childNodes.splice(index, 1);
  }
}

export function sanitizeStyleText(text, scope) {
  if (!text) {
    return text;
  }
  let output = text
    .replace(/\/\*[#@]\s*sourceMappingURL=[^*]*\*\//g, "")
    .replace(/\/\/[#@]\s*sourceMappingURL=.*$/gm, "");
  output = output.replace(
    /url\(\s*(?:"([^"]*)"|'([^']*)'|([^)'"\s]+))\s*\)/gi,
    (match, doubleQuoted, singleQuoted, bare) => {
      const value = doubleQuoted ?? singleQuoted ?? bare ?? "";
      return containsForbidden(value, scope) ? 'url("/assets/public-mark.svg")' : match;
    },
  );
  return sanitizeText(output, scope);
}

export function sanitizeScriptText(text, scope) {
  if (!text) {
    return text;
  }
  const output = text
    .replace(/\/\/[#@]\s*sourceMappingURL=.*$/gm, "")
    .replace(/\/\*[#@]\s*sourceMappingURL=[^*]*\*\//g, "");
  return sanitizeText(output, scope);
}

export function sanitizeHtmlDocument(html, pagePath, scope) {
  const document = parse(html, { sourceCodeLocationInfo: false });
  const removals = [];

  const resolveFallback = (node, rawValue) =>
    attr(node, "data-public-href") ||
    fallbackForValue(scope, rawValue) ||
    "/configuration.html#calibration";

  walk(document, (node, parent) => {
    if (node.nodeName === "#comment") {
      if (containsForbidden(node.data ?? "", scope)) {
        removals.push([parent, node]);
      }
      return;
    }

    if (!isElement(node)) {
      return;
    }

    const tag = node.tagName;
    const src = attr(node, "src");
    const href = attr(node, "href");

    if (tag === "script" && src && (containsForbidden(src, scope) || isInternalResource(scope, src))) {
      removals.push([parent, node]);
      return;
    }
    if (tag === "link" && href && (containsForbidden(href, scope) || isInternalResource(scope, href))) {
      removals.push([parent, node]);
      return;
    }

    if (tag === "a" && href) {
      if (containsForbidden(href, scope) || isInternalResource(scope, href)) {
        setAttr(node, "href", resolveFallback(node, href));
      }
      removeAttr(node, "data-public-href");
    }

    if (attr(node, "style")) {
      setAttr(node, "style", sanitizeStyleText(attr(node, "style"), scope));
    }

    for (const item of node.attrs ?? []) {
      if (item.name === "data-public-href" || item.name === "data-internal-preview") {
        continue;
      }
      if (containsForbidden(item.value, scope)) {
        if (item.name === "href" || item.name === "src" || item.name === "poster") {
          item.value = resolveFallback(node, item.value);
        } else {
          item.value = sanitizeText(item.value, scope);
        }
      }
    }

    if (tag === "style") {
      for (const child of node.childNodes ?? []) {
        if (child.nodeName === "#text") {
          child.value = sanitizeStyleText(child.value, scope);
        }
      }
    }

    if (tag === "script" && !src) {
      for (const child of node.childNodes ?? []) {
        if (child.nodeName === "#text") {
          child.value = sanitizeScriptText(child.value, scope);
        }
      }
    }
  });

  for (const [parent, node] of removals) {
    removeNode(parent, node);
  }

  walk(document, (node) => {
    if (isElement(node)) {
      removeAttr(node, "data-public-href");
      removeAttr(node, "data-internal-preview");
    }
  });

  let output = serialize(document);
  if (containsForbidden(output, scope)) {
    output = sanitizeText(output, scope);
  }
  return output;
}

function directCellNodes(row) {
  return (row.childNodes ?? []).filter(
    (node) => isElement(node) && (node.tagName === "th" || node.tagName === "td"),
  );
}

function tableRows(table) {
  const rows = [];
  walk(table, (node) => {
    if (isElement(node) && node.tagName === "tr") {
      rows.push(node);
    }
  });
  return rows;
}

export function normalizeInternalHref(href, pagePath) {
  if (typeof href !== "string" || href.length === 0) {
    return "";
  }
  try {
    const url = new URL(href, `https://public.invalid${pagePath}`);
    return `${url.pathname}${url.search}${url.hash}`;
  } catch {
    return href;
  }
}

export function extractPageModel(html, pagePath) {
  const document = parse(html);
  const htmlNode = findElements(document, (node) => node.tagName === "html")[0];
  const titleNode = findElements(document, (node) => node.tagName === "title")[0];
  const headings = findElements(document, (node) => /^h[1-6]$/.test(node.tagName)).map((node) => ({
    level: Number(node.tagName.slice(1)),
    text: normalizeText(textContent(node)),
    id: attr(node, "id") ?? "",
  }));
  const emphasis = findElements(document, (node) =>
    ["strong", "b", "em", "i", "mark"].includes(node.tagName),
  ).map((node) => ({ tag: node.tagName, text: normalizeText(textContent(node)) }));

  const tables = findElements(document, (node) => node.tagName === "table").map((table) => {
    const captionNode = findElements(table, (node) => node.tagName === "caption")[0];
    const rows = tableRows(table).map((row, rowIndex) => ({
      rowIndex,
      cells: directCellNodes(row).map((cell, cellIndex) => ({
        tag: cell.tagName,
        text: normalizeText(textContent(cell)),
        cellIndex,
        colSpan: Number(attr(cell, "colspan") ?? 1),
        rowSpan: Number(attr(cell, "rowspan") ?? 1),
        scope: attr(cell, "scope") ?? "",
        headers: normalizeText(attr(cell, "headers") ?? ""),
      })),
    }));
    return {
      id: attr(table, "id") ?? "",
      caption: normalizeText(textContent(captionNode)),
      rows,
    };
  });

  const links = findElements(document, (node) => node.tagName === "a" && hasAttr(node, "href")).map(
    (node) => {
      const rawHref = attr(node, "data-public-href") ?? attr(node, "href") ?? "";
      return {
        text: normalizeText(textContent(node)),
        href: normalizeInternalHref(rawHref, pagePath),
      };
    },
  );

  const ids = findElements(document, (node) => hasAttr(node, "id"))
    .map((node) => attr(node, "id"))
    .filter(Boolean);

  const resources = [
    ...findElements(document, (node) => node.tagName === "link" && hasAttr(node, "href")).map(
      (node) => attr(node, "href"),
    ),
    ...findElements(document, (node) => node.tagName === "script" && hasAttr(node, "src")).map(
      (node) => attr(node, "src"),
    ),
  ].filter((value) => value && !containsForbidden(value, { forbiddenTokens: [] }));

  return {
    path: pagePath,
    lang: attr(htmlNode, "lang") ?? "",
    title: normalizeText(textContent(titleNode)),
    headings,
    emphasis,
    tables,
    links,
    ids: [...new Set(ids)],
    resources: [...new Set(resources)],
  };
}

export function collectDocumentIds(html) {
  const document = parse(html);
  return findElements(document, (node) => hasAttr(node, "id"))
    .map((node) => attr(node, "id"))
    .filter(Boolean);
}
