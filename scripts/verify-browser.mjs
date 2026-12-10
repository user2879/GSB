import { existsSync, readdirSync } from "node:fs";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright";
import { startStaticServer } from "./lib/server.mjs";
import { readJson } from "./lib/report.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const PUBLIC = path.join(ROOT, "public");
const ARTIFACTS = path.join(ROOT, "artifacts");
const REPORT_PATH = path.join(ARTIFACTS, "public-surface-report.json");
const RESULT_PATH = path.join(ARTIFACTS, "browser-verification.json");

const VIEWPORTS = [
  { name: "desktop", width: 1366, height: 768 },
  { name: "mobile", width: 480, height: 900 },
];

function compareValues(kind, pagePath, viewport, expected, actual, failures) {
  const expectedJson = JSON.stringify(expected);
  const actualJson = JSON.stringify(actual);
  if (expectedJson !== actualJson) {
    failures.push({
      kind,
      page: pagePath,
      viewport: viewport.name,
      expectedSummary: expectedJson.slice(0, 500),
      actualSummary: actualJson.slice(0, 500),
    });
    return false;
  }
  return true;
}

function findChromiumExecutable() {
  if (process.env.CHROME_PATH && existsSync(process.env.CHROME_PATH)) {
    return process.env.CHROME_PATH;
  }

  const roots = new Set([
    process.env.PLAYWRIGHT_BROWSERS_PATH,
    path.join(process.env.HOME ?? "", ".cache", "ms-playwright"),
    path.join(os.homedir(), ".cache", "ms-playwright"),
    path.join("/home", os.userInfo().username, ".cache", "ms-playwright"),
    "/home/zsl/.cache/ms-playwright",
    "/root/.cache/ms-playwright",
  ]);

  const candidates = [];
  for (const root of roots) {
    if (!root || !existsSync(root)) {
      continue;
    }
    let entries = [];
    try {
      entries = readdirSync(root, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const entry of entries) {
      if (!entry.isDirectory() && !entry.isSymbolicLink()) {
        continue;
      }
      if (entry.name.startsWith("chromium-") && !entry.name.includes("headless")) {
        candidates.push(path.join(root, entry.name, "chrome-linux64", "chrome"));
        candidates.push(path.join(root, entry.name, "chrome-linux", "chrome"));
      }
      if (entry.name.startsWith("chromium_headless_shell-")) {
        candidates.push(
          path.join(root, entry.name, "chrome-headless-shell-linux64", "chrome-headless-shell"),
        );
      }
    }
  }

  try {
    candidates.push(chromium.executablePath());
  } catch {
    // The bundled path can point at a stale runtime home; the cache scan above is authoritative.
  }

  return candidates.find((candidate) => candidate && existsSync(candidate)) ?? null;
}

function configureBrowserLibraries() {
  const bundledLibraryRoot = path.join(ROOT, ".playwright-libs", "root", "usr", "lib", "x86_64-linux-gnu");
  if (!existsSync(bundledLibraryRoot)) {
    return;
  }
  const current = process.env.LD_LIBRARY_PATH;
  process.env.LD_LIBRARY_PATH = current
    ? `${bundledLibraryRoot}:${current}`
    : bundledLibraryRoot;
}

function expectedPublicPages(report) {
  return report.resources
    .filter(
      (resource) =>
        resource.path.endsWith(".html") &&
        resource.pageModel &&
        resource.publication?.status?.startsWith("published"),
    )
    .map((resource) => resource.pageModel)
    .sort((left, right) => left.path.localeCompare(right.path, "en"));
}

async function extractBrowserModel(page) {
  return page.evaluate(() => {
    const normalize = (value) => String(value ?? "").replace(/\s+/g, " ").trim();
    const elements = [...document.querySelectorAll("h1,h2,h3,h4,h5,h6,strong,b,em,i,mark,a[href],table th,table td")];
    const hiddenSemanticElements = elements
      .filter((element) => {
        const style = getComputedStyle(element);
        const rect = element.getBoundingClientRect();
        return (
          style.display === "none" ||
          style.visibility === "hidden" ||
          rect.width === 0 ||
          rect.height === 0
        );
      })
      .map((element) => `${element.tagName.toLowerCase()}:${normalize(element.textContent).slice(0, 80)}`);

    const headings = [...document.querySelectorAll("h1,h2,h3,h4,h5,h6")].map((heading) => ({
      level: Number(heading.tagName.slice(1)),
      text: normalize(heading.textContent),
      id: heading.id ?? "",
    }));

    const emphasis = [...document.querySelectorAll("strong,b,em,i,mark")].map((element) => {
      const style = getComputedStyle(element);
      return {
        tag: element.tagName.toLowerCase(),
        text: normalize(element.textContent),
        fontWeight: Number.parseInt(style.fontWeight, 10) || (style.fontWeight === "bold" ? 700 : 400),
        fontStyle: style.fontStyle,
      };
    });

    const tables = [...document.querySelectorAll("table")].map((table) => ({
      id: table.id ?? "",
      caption: normalize(table.caption?.textContent ?? ""),
      rows: [...table.rows].map((row) => ({
        rowIndex: row.rowIndex,
        cells: [...row.cells].map((cell) => ({
          tag: cell.tagName.toLowerCase(),
          text: normalize(cell.textContent),
          cellIndex: cell.cellIndex,
          colSpan: cell.colSpan,
          rowSpan: cell.rowSpan,
          scope: cell.getAttribute("scope") ?? "",
          headers: normalize(cell.getAttribute("headers") ?? ""),
        })),
      })),
    }));
    const tableOverflows = [...document.querySelectorAll("table")].filter(
      (table) => table.scrollWidth > table.clientWidth + 1,
    ).length;

    const links = [...document.querySelectorAll("a[href]")].map((link) => {
      const url = new URL(link.href, window.location.href);
      return {
        text: normalize(link.textContent),
        href: `${url.pathname}${url.search}${url.hash}`,
      };
    });

    return {
      lang: document.documentElement.lang,
      title: normalize(document.title),
      headings,
      emphasis,
      tables,
      tableOverflows,
      links,
      ids: [...new Set([...document.querySelectorAll("[id]")].map((element) => element.id).filter(Boolean))],
      hiddenSemanticElements,
    };
  });
}

function headingHierarchyFailures(headings) {
  const failures = [];
  let previousLevel = 0;
  for (let index = 0; index < headings.length; index += 1) {
    const heading = headings[index];
    if (index === 0 && heading.level !== 1) {
      failures.push(`首标题不是 h1: h${heading.level}`);
    }
    if (previousLevel > 0 && heading.level > previousLevel + 1) {
      failures.push(`标题层级跳级: h${previousLevel} -> h${heading.level}`);
    }
    previousLevel = heading.level;
  }
  return failures;
}

async function verifyViewport(browser, origin, viewport, models, allFailures) {
  const context = await browser.newContext({ viewport: { width: viewport.width, height: viewport.height } });
  const page = await context.newPage();
  const pageErrors = [];
  const mapRequests = [];
  page.on("pageerror", (error) => pageErrors.push(error.message));
  page.on("request", (request) => {
    if (/\.map(?:$|\?)/.test(request.url())) {
      mapRequests.push(request.url());
    }
  });

  const loadedIds = new Map();
  const loadedStatuses = new Map();
  let pagesChecked = 0;
  let linkTargetsChecked = 0;
  let clickChecks = 0;
  let linkFailures = 0;
  let hiddenSemanticCount = 0;
  let tableOverflowCount = 0;

  for (const expected of models) {
    const response = await page.goto(`${origin}${expected.path}`, {
      waitUntil: "domcontentloaded",
      timeout: 30_000,
    });
    loadedStatuses.set(expected.path, response?.status() ?? 0);
    if (!response || response.status() !== 200) {
      allFailures.push({
        kind: "page-status",
        page: expected.path,
        viewport: viewport.name,
        expectedSummary: "200",
        actualSummary: String(response?.status() ?? 0),
      });
      continue;
    }

    const actual = await extractBrowserModel(page);
    loadedIds.set(expected.path, new Set(actual.ids));
    pagesChecked += 1;
    hiddenSemanticCount += actual.hiddenSemanticElements.length;
    tableOverflowCount += actual.tableOverflows;

    compareValues("lang", expected.path, viewport, expected.lang, actual.lang, allFailures);
    compareValues("title", expected.path, viewport, expected.title, actual.title, allFailures);
    compareValues("headings", expected.path, viewport, expected.headings, actual.headings, allFailures);
    compareValues(
      "emphasis",
      expected.path,
      viewport,
      expected.emphasis,
      actual.emphasis.map(({ tag, text }) => ({ tag, text })),
      allFailures,
    );
    compareValues("tables", expected.path, viewport, expected.tables, actual.tables, allFailures);
    compareValues("links", expected.path, viewport, expected.links, actual.links, allFailures);
    compareValues("ids", expected.path, viewport, expected.ids, actual.ids, allFailures);

    const hierarchy = headingHierarchyFailures(actual.headings);
    for (const issue of hierarchy) {
      allFailures.push({
        kind: "heading-hierarchy",
        page: expected.path,
        viewport: viewport.name,
        expectedSummary: "h1 then contiguous levels",
        actualSummary: issue,
      });
    }

    for (const emphasis of actual.emphasis) {
      if (["strong", "b"].includes(emphasis.tag) && emphasis.fontWeight < 600) {
        allFailures.push({
          kind: "emphasis-style",
          page: expected.path,
          viewport: viewport.name,
          expectedSummary: "strong/b fontWeight >= 600",
          actualSummary: String(emphasis.fontWeight),
        });
      }
      if (["em", "i"].includes(emphasis.tag) && emphasis.fontStyle !== "italic") {
        allFailures.push({
          kind: "emphasis-style",
          page: expected.path,
          viewport: viewport.name,
          expectedSummary: "em/i fontStyle italic",
          actualSummary: emphasis.fontStyle,
        });
      }
    }
  }

  for (const expected of models) {
    for (const link of expected.links) {
      linkTargetsChecked += 1;
      let target;
      try {
        target = new URL(link.href, `${origin}${expected.path}`);
      } catch {
        linkFailures += 1;
        allFailures.push({
          kind: "link-target",
          page: expected.path,
          viewport: viewport.name,
          expectedSummary: "valid URL",
          actualSummary: link.href,
        });
        continue;
      }
      if (target.origin !== origin || !loadedStatuses.has(target.pathname)) {
        linkFailures += 1;
        allFailures.push({
          kind: "link-target",
          page: expected.path,
          viewport: viewport.name,
          expectedSummary: "same-origin published target",
          actualSummary: link.href,
        });
        continue;
      }
      if (loadedStatuses.get(target.pathname) !== 200) {
        linkFailures += 1;
        allFailures.push({
          kind: "link-status",
          page: expected.path,
          viewport: viewport.name,
          expectedSummary: "200",
          actualSummary: `${target.pathname}:${loadedStatuses.get(target.pathname)}`,
        });
      }
      const hash = decodeURIComponent(target.hash.replace(/^#/, ""));
      if (hash) {
        const ids = loadedIds.get(target.pathname);
        if (!ids?.has(hash)) {
          linkFailures += 1;
          allFailures.push({
            kind: "link-fragment",
            page: expected.path,
            viewport: viewport.name,
            expectedSummary: `${target.pathname}#${hash}`,
            actualSummary: "fragment target not found",
          });
        }
      }
    }
  }

  await page.goto(`${origin}/index.html`, { waitUntil: "domcontentloaded" });
  await page.screenshot({
    path: path.join(ARTIFACTS, `render-${viewport.width}x${viewport.height}.png`),
    fullPage: false,
  });

  const parameterPage = models.find((model) => model.path === "/devices/device-004.html")
    ?? models.find((model) => model.path.startsWith("/devices/"));
  if (parameterPage) {
    await page.goto(`${origin}${parameterPage.path}`, { waitUntil: "domcontentloaded" });
    await page.locator("#params").scrollIntoViewIfNeeded();
    await page.screenshot({
      path: path.join(ARTIFACTS, `render-params-${viewport.width}x${viewport.height}.png`),
      fullPage: false,
    });
  }

  if (models.some((model) => model.path === "/devices/device-001.html")) {
    await page.goto(`${origin}/index.html`, { waitUntil: "domcontentloaded" });
    await Promise.all([
      page.waitForURL("**/devices/device-001.html", { timeout: 10_000 }),
      page.locator('a[href="/devices/device-001.html"]').first().click(),
    ]);
    if (new URL(page.url()).pathname === "/devices/device-001.html") {
      clickChecks += 1;
    } else {
      allFailures.push({
        kind: "click-navigation",
        page: "/index.html",
        viewport: viewport.name,
        expectedSummary: "/devices/device-001.html",
        actualSummary: new URL(page.url()).pathname,
      });
    }

    await Promise.all([
      page.waitForURL("**/configuration.html#safety", { timeout: 10_000 }),
      page.locator('a[href="/configuration.html#safety"]').first().click(),
    ]);
    const clickedUrl = new URL(page.url());
    const fragmentPresent = await page.evaluate(() => Boolean(document.getElementById("safety")));
    if (clickedUrl.pathname === "/configuration.html" && clickedUrl.hash === "#safety" && fragmentPresent) {
      clickChecks += 1;
    } else {
      allFailures.push({
        kind: "click-navigation",
        page: "/devices/device-001.html",
        viewport: viewport.name,
        expectedSummary: "/configuration.html#safety with target",
        actualSummary: `${clickedUrl.pathname}${clickedUrl.hash}:${fragmentPresent}`,
      });
    }
  }

  await context.close();
  return {
    viewport: { width: viewport.width, height: viewport.height },
    pagesChecked,
    linkTargetsChecked,
    clickChecks,
    linkFailures,
    hiddenSemanticElements: hiddenSemanticCount,
    tableOverflows: tableOverflowCount,
    pageErrors: [...new Set(pageErrors)],
    mapRequests: [...new Set(mapRequests)],
  };
}

async function main() {
  await mkdir(ARTIFACTS, { recursive: true });
  const report = await readJson(REPORT_PATH);
  if (!report.verification?.pass) {
    throw new Error("公开面判定未通过，拒绝执行浏览器呈现验收");
  }
  const models = expectedPublicPages(report);
  if (models.length !== report.build.pageCount) {
    throw new Error(`页面模型数量 ${models.length} 与构建页数 ${report.build.pageCount} 不一致`);
  }

  const executablePath = findChromiumExecutable();
  if (!executablePath) {
    throw new Error(
      "未找到 Chromium。请设置 CHROME_PATH，或执行 npx playwright install chromium。",
    );
  }
  configureBrowserLibraries();

  const server = await startStaticServer(PUBLIC);
  const browser = await chromium.launch({
    headless: true,
    executablePath,
    args: ["--no-sandbox", "--disable-dev-shm-usage"],
  });

  const failures = [];
  const viewportResults = [];
  try {
    for (const viewport of VIEWPORTS) {
      viewportResults.push(await verifyViewport(browser, server.origin, viewport, models, failures));
    }
  } finally {
    await browser.close();
    await server.close();
  }

  const result = {
    generatedAt: new Date().toISOString(),
    executablePath,
    viewports: VIEWPORTS,
    pageCount: models.length,
    totals: {
      pagesChecked: viewportResults.reduce((sum, item) => sum + item.pagesChecked, 0),
      linkTargetsChecked: viewportResults.reduce((sum, item) => sum + item.linkTargetsChecked, 0),
      clickChecks: viewportResults.reduce((sum, item) => sum + item.clickChecks, 0),
      linkFailures: viewportResults.reduce((sum, item) => sum + item.linkFailures, 0),
      hiddenSemanticElements: viewportResults.reduce(
        (sum, item) => sum + item.hiddenSemanticElements,
        0,
      ),
      tableOverflows: viewportResults.reduce((sum, item) => sum + item.tableOverflows, 0),
      pageErrors: viewportResults.reduce((sum, item) => sum + item.pageErrors.length, 0),
      mapRequests: viewportResults.reduce((sum, item) => sum + item.mapRequests.length, 0),
      mismatchCount: failures.length,
    },
    viewportResults,
    failures: failures.slice(0, 100),
  };
  result.pass =
    result.totals.mismatchCount === 0 &&
    result.totals.linkFailures === 0 &&
    result.totals.hiddenSemanticElements === 0 &&
    result.totals.tableOverflows === 0 &&
    result.totals.pageErrors === 0 &&
    result.totals.mapRequests === 0 &&
    result.totals.pagesChecked === models.length * VIEWPORTS.length &&
    result.totals.clickChecks === VIEWPORTS.length * 2;

  await writeFile(RESULT_PATH, `${JSON.stringify(result, null, 2)}\n`, "utf8");
  console.log(
    JSON.stringify({
      pass: result.pass,
      pageCount: result.pageCount,
      pagesChecked: result.totals.pagesChecked,
      mismatchCount: result.totals.mismatchCount,
      linkFailures: result.totals.linkFailures,
      hiddenSemanticElements: result.totals.hiddenSemanticElements,
      tableOverflows: result.totals.tableOverflows,
      pageErrors: result.totals.pageErrors,
      mapRequests: result.totals.mapRequests,
      clickChecks: result.totals.clickChecks,
    }),
  );
  if (!result.pass) {
    process.exitCode = 1;
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
