import assert from "node:assert/strict";
import test from "node:test";
import { extractPageModel, sanitizeHtmlDocument } from "../scripts/lib/dom.mjs";
import { containsForbidden, loadScope } from "../scripts/lib/paths.mjs";

const ROOT = process.cwd();

test("DOM sanitization preserves headings, emphasis, tables and link fallback", async () => {
  const scope = await loadScope(ROOT);
  const pagePath = "/devices/device-999.html";
  const html = `<!doctype html><html lang="zh-CN"><head><title>样例</title>
  <style>.hero{color:#123;background:url("${ROOT}/assets/private.svg")}</style>
  <script>window.__BUILD__={"root":"${ROOT}/src","preview":"/internal/preview/calibration.html#calibration"};</script>
  </head><body><main>
  <h1 id="overview">样例设备</h1><h2 id="params">参数表</h2>
  <p><strong>现场复核</strong>与<em>允许范围</em></p>
  <table id="sample"><caption>参数</caption><thead><tr><th scope="col" id="h1">参数</th><th scope="col" id="h2">范围</th></tr></thead>
  <tbody><tr><th scope="row" id="r1" headers="h1">电压</th><td headers="r1 h2">380 V</td></tr></tbody></table>
  <a href="/internal/preview/calibration.html#calibration" data-public-href="/configuration.html#calibration" data-internal-preview="true">标定</a>
  </main></body></html>`;
  const sanitized = sanitizeHtmlDocument(html, pagePath, scope);
  assert.equal(containsForbidden(sanitized, scope), false);
  assert.equal(sanitized.includes("data-public-href"), false);
  assert.equal(sanitized.includes("sourceMappingURL"), false);

  const model = extractPageModel(sanitized, pagePath);
  assert.deepEqual(
    model.headings.map((item) => [item.level, item.text]),
    [
      [1, "样例设备"],
      [2, "参数表"],
    ],
  );
  assert.deepEqual(
    model.emphasis.map((item) => [item.tag, item.text]),
    [
      ["strong", "现场复核"],
      ["em", "允许范围"],
    ],
  );
  assert.equal(model.tables.length, 1);
  assert.deepEqual(
    model.tables[0].rows.map((row) => row.cells.map((cell) => [cell.tag, cell.text, cell.scope])),
    [
      [
        ["th", "参数", "col"],
        ["th", "范围", "col"],
      ],
      [
        ["th", "电压", "row"],
        ["td", "380 V", ""],
      ],
    ],
  );
  assert.equal(model.links[0].href, "/configuration.html#calibration");
});
