import { build as esbuild } from "esbuild";
import { copyFile, mkdir, readdir, rm, stat, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { extractPageModel } from "./lib/dom.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const DIST = path.join(ROOT, "dist");
const BUILD_ROOT = ROOT.replaceAll("\\", "/");
const INTERNAL_PREVIEW = "/internal/preview/calibration.html";

function parseArgs(argv) {
  let pages = Number(process.env.SITE_PAGES ?? process.env.PAGES ?? process.env.PAGE_COUNT ?? 80);
  for (let index = 0; index < argv.length; index += 1) {
    const arg = argv[index];
    if (arg === "--pages") {
      pages = Number(argv[index + 1]);
      index += 1;
    } else if (arg.startsWith("--pages=")) {
      pages = Number(arg.slice("--pages=".length));
    }
  }
  if (!Number.isInteger(pages) || pages < 80 || pages > 200) {
    throw new Error(`页面数量必须是 80 至 200 的整数，收到: ${pages}`);
  }
  return { pages };
}

const escapeHtml = (value) =>
  String(value)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;");

const escapeAttr = (value) =>
  escapeHtml(value)
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#39;");

const jsonForScript = (value) => JSON.stringify(value).replaceAll("<", "\\u003c");

const MODELS = [
  "GSB-8000",
  "GSB-8100",
  "GSB-8200",
  "GSB-8400",
  "GSB-8600",
  "GSB-8800",
  "GSB-9000",
  "GSB-9200",
];

const ZONES = ["制样区", "温控区", "分析区", "包装区", "清洗区", "校准区"];

const CONFIG_SECTIONS = [
  {
    id: "safety",
    title: "安全联锁与权限",
    profile: "safety",
    summary: "确认门禁、急停与维护权限的联锁顺序。",
  },
  {
    id: "sampling",
    title: "采样周期配置",
    profile: "sampling",
    summary: "按现场节拍设置稳态采样与复测间隔。",
  },
  {
    id: "calibration",
    title: "标定与补偿",
    profile: "calibration",
    summary: "录入标准件编号、温度补偿与环境修正。",
  },
  {
    id: "alarm",
    title: "报警阈值配置",
    profile: "alarm",
    summary: "设置预警、告警与停机值，并保留回差。",
  },
  {
    id: "network",
    title: "现场网络与时钟",
    profile: "network",
    summary: "核对静态地址、时间源与断线重连策略。",
  },
  {
    id: "firmware",
    title: "固件与版本回退",
    profile: "firmware",
    summary: "登记控制器、采集板与显示单元的版本。",
  },
];

const PARAMETER_BLUEPRINTS = [
  ["额定电压", "380 V", "400 V", "342–418 V", "上电前测量相间电压并记录"],
  ["稳态采样周期", "2.0 s", "2.5 s", "1.5–3.0 s", "与产线节拍同步后锁存"],
  ["温度补偿", "22.4 ℃", "23.1 ℃", "18–28 ℃", "标准件温度需同步录入"],
  ["压力上限", "0.62 MPa", "0.65 MPa", "0.55–0.70 MPa", "超过上限触发一级联锁"],
  ["门禁延时", "1.2 s", "1.5 s", "0.8–2.0 s", "检修门关闭后重新计时"],
  ["通信重连", "3 次", "4 次", "2–5 次", "重连失败后保持本地安全状态"],
  ["校准间隔", "168 h", "168 h", "≤ 200 h", "到期前完成标准件复核"],
  ["急停回路", "闭合", "闭合", "必须闭合", "每日班前点检并签字"],
];

function deviceFor(index, count) {
  const serial = String(index + 1).padStart(3, "0");
  const model = MODELS[index % MODELS.length];
  const zone = ZONES[index % ZONES.length];
  const profile = CONFIG_SECTIONS[index % CONFIG_SECTIONS.length];
  return {
    id: `DEV-${serial}`,
    serial,
    model,
    zone,
    profile,
    path: `/devices/device-${serial}.html`,
    title: `${model} 设备控制说明 · ${zone}`,
    count,
  };
}

function nav() {
  return `
    <nav class="site-nav" aria-label="主导航" data-site-nav>
      <ul>
        <li><a href="/index.html">设备目录</a></li>
        <li><a href="/configuration.html#safety">配置说明</a></li>
        <li><a href="/configuration.html#calibration">标定基准</a></li>
      </ul>
    </nav>`;
}

function header() {
  return `
  <header class="site-header">
    <div class="site-header__inner">
      <a class="site-brand" href="/index.html">GSB 设备控制说明站</a>
      ${nav()}
    </div>
  </header>`;
}

function footer(pageCount) {
  return `
  <footer class="site-footer">
    <div class="site-footer__inner">对外运维资料 · 本批 ${pageCount} 页 · 参数仅适用于已登记的现场机型</div>
  </footer>`;
}

function documentShell({ title, head = "", bodyAttrs = "", main, pageCount }) {
  return `<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>${escapeHtml(title)}</title>
  <meta name="description" content="设备控制说明、参数对照与配置入口">
  <link rel="stylesheet" href="/assets/shared.css">
  <script src="/assets/device-console.js" defer></script>
  ${head}
</head>
<body${bodyAttrs}>
  ${header()}
  <main>
${main}
  </main>
  ${footer(pageCount)}
</body>
</html>
`;
}

function parameterTable(device) {
  const tableId = `${device.id.toLowerCase()}-parameters`;
  const headers = ["参数", "机型 A 实测", "机型 B 实测", "允许范围", "现场核对说明"];
  const headerIds = headers.map((_, index) => `${tableId}-h${index}`);
  const rows = PARAMETER_BLUEPRINTS.map((row, rowIndex) => {
    const rowHeaderId = `${tableId}-r${rowIndex + 1}`;
    return `<tr>
      <th scope="row" id="${rowHeaderId}" headers="${headerIds[0]}">${escapeHtml(row[0])}</th>
      <td headers="${rowHeaderId} ${headerIds[1]}">${escapeHtml(row[1])}</td>
      <td headers="${rowHeaderId} ${headerIds[2]}">${escapeHtml(row[2])}</td>
      <td headers="${rowHeaderId} ${headerIds[3]}">${escapeHtml(row[3])}</td>
      <td headers="${rowHeaderId} ${headerIds[4]}">${escapeHtml(row[4])}</td>
    </tr>`;
  }).join("\n");

  return `<div class="table-scroll" role="region" aria-label="设备参数对照表" tabindex="0">
    <table class="parameter-table" id="${tableId}">
      <caption>${escapeHtml(device.model)}（${escapeHtml(device.id)}）参数对照表</caption>
      <thead>
        <tr>${headers
          .map(
            (header, index) =>
              `<th scope="col" id="${headerIds[index]}">${escapeHtml(header)}</th>`,
          )
          .join("")}</tr>
      </thead>
      <tbody>
        ${rows}
      </tbody>
    </table>
  </div>`;
}

function devicePage(device) {
  const leakInline = Number(device.serial) % 4 === 0;
  const sharedExternalLeak = Number(device.serial) % 11 === 0;
  const internalHref = `${INTERNAL_PREVIEW}#${device.profile.id}`;
  const fallbackHref = `/configuration.html#${device.profile.id}`;
  const color = ["#145c8e", "#7a4b15", "#2d6a4f", "#713f73"][Number(device.serial) % 4];

  const inlineStyle = `<style data-page-style>
    .device-hero { border-left-color: ${color}; background-image: linear-gradient(135deg, color-mix(in srgb, ${color} 11%, white), transparent 58%); }
    .device-hero::before { content: "${escapeAttr(device.zone)}"; position: absolute; right: 18px; top: 12px; color: ${color}; font-size: .78rem; font-weight: 700; letter-spacing: .08em; }
    ${leakInline ? `.device-hero::after { content: ""; position: absolute; inset: auto 8px 8px auto; width: 22px; height: 22px; opacity: .32; background: url("${BUILD_ROOT}/assets/private-watermark.svg") center / contain no-repeat; }` : ""}
  </style>`;

  const inlineScript = `<script data-page-context>
    window.__PAGE_IDENTIFIER__ = ${jsonForScript({ id: device.id, model: device.model, section: device.profile.id })};
    ${leakInline ? `window.__BUILD_CONTEXT__ = ${jsonForScript({ buildRoot: `${BUILD_ROOT}/src`, preview: internalHref })};` : ""}
  </script>`;

  const previous = Number(device.serial) > 1 ? Number(device.serial) - 1 : device.count;
  const next = Number(device.serial) < device.count ? Number(device.serial) + 1 : 1;
  const previousPath = `/devices/device-${String(previous).padStart(3, "0")}.html`;
  const nextPath = `/devices/device-${String(next).padStart(3, "0")}.html`;

  const main = `
    <ol class="breadcrumbs" aria-label="面包屑">
      <li><a href="/index.html">设备目录</a></li>
      <li>${escapeHtml(device.zone)}</li>
      <li>${escapeHtml(device.id)}</li>
    </ol>
    <article class="device-hero" data-device-page data-device-id="${escapeAttr(device.id)}" data-model="${escapeAttr(device.model)}" data-public-config-href="${escapeAttr(fallbackHref)}"${leakInline ? ` data-preview-href="${escapeAttr(internalHref)}"` : ""}>
      <h1 id="overview">${escapeHtml(device.model)} 设备控制说明</h1>
      <dl class="device-hero__meta">
        <div><dt>设备编号</dt><dd>${escapeHtml(device.id)}</dd></div>
        <div><dt>现场区域</dt><dd>${escapeHtml(device.zone)}</dd></div>
        <div><dt>控制配置</dt><dd><a href="/configuration.html#${escapeAttr(device.profile.id)}">${escapeHtml(device.profile.title)}</a></dd></div>
      </dl>
    </article>

    <section class="section-card" aria-labelledby="controls">
      <h2 id="controls">控制流程与联锁</h2>
      <p>本页用于<strong>现场运维交接</strong>，所有操作必须由当班负责人复核。设备启动前先确认<em>门禁闭合、急停复位、气路压力稳定</em>，再进入自动流程。</p>
      <h3 id="preflight">启动前检查</h3>
      <p>检查标准件有效期与采样管路洁净度。若上一班次记录为<strong>待复测</strong>，本次不得跳过预热阶段。</p>
      <h3 id="interlocks">运行时联锁</h3>
      <p>压力、温度或门禁任一信号越界时，控制器会执行<em>降速、隔离与本地保持</em>。恢复前须在参数表中核对现场机型对应的允许范围。</p>
      <h4 id="emergency-stop">紧急停机</h4>
      <p class="note">急停后不得直接复位运行，应先记录<strong>停机时刻、工位与首条报警码</strong>，再按配置说明完成复核。</p>
    </section>

    <section class="section-card" aria-labelledby="params">
      <h2 id="params">设备参数对照表</h2>
      <p>下表列宽、表头与行首参数名共同确定单元格归属。请勿只按数值位置判断，现场机型变化时以<strong>参数名与允许范围</strong>两项共同核对。</p>
      ${parameterTable(device)}
    </section>

    <section class="section-card" aria-labelledby="configuration">
      <h2 id="configuration">配置与跳转</h2>
      <p>当前设备主要使用<strong>${escapeHtml(device.profile.title)}</strong>。跳转目标均指向公开配置说明中的对应小节。</p>
      <ul class="link-list">
        <li><a href="/configuration.html#safety">安全联锁与权限配置</a></li>
        <li><a href="/configuration.html#sampling">采样周期与复测配置</a></li>
        <li><a href="/configuration.html#${escapeAttr(device.profile.id)}">${escapeHtml(device.profile.title)}（本机型）</a></li>
        ${leakInline ? `<li><a href="${escapeAttr(internalHref)}" data-public-href="${escapeAttr(fallbackHref)}" data-internal-preview="true">标定预览（公开回退至本机型配置）</a></li>` : ""}
      </ul>
      <p class="page-id">相邻设备：<a href="${previousPath}">上一台</a> · <a href="${nextPath}">下一台</a> · <a href="/index.html#directory">返回设备目录</a></p>
    </section>

    ${sharedExternalLeak ? '<script src="/assets/internal-preview.js" defer></script>' : ""}
  `;

  const html = documentShell({
    title: device.title,
    head: `${inlineStyle}\n  ${inlineScript}`,
    bodyAttrs: ` data-page-kind="device" data-device-id="${escapeAttr(device.id)}"`,
    main,
    pageCount: device.count,
  });
  return { html, targetBytes: pageTargetBytes(Number(device.serial) - 1, device.count), leakInline };
}

function pageTargetBytes(index, count) {
  if (count <= 1) {
    return 400 * 1024;
  }
  if (index === 0) {
    return 6 * 1024;
  }
  if (index === count - 1) {
    return 400 * 1024;
  }
  return (12 + ((index * 37) % 19)) * 1024;
}

function padToTarget(html, targetBytes, label) {
  const currentBytes = Buffer.byteLength(html);
  if (currentBytes >= targetBytes) {
    return html;
  }
  const paragraph = `<p>${escapeHtml(label)}核对记录：按工位顺序记录环境温度、标准件编号、首轮读数、复测读数、操作者与复核者。遇到参数越界时先保持本地安全状态，再依据公开配置说明逐项处置，不得以经验值覆盖机型允许范围。</p>`;
  const paragraphBytes = Buffer.byteLength(paragraph);
  const sectionOverhead = Buffer.byteLength(
    '<section class="section-card" id="field-notes"><h2>现场连续运行核对附录</h2><h3>逐项记录</h3></section>',
  );
  const needed = targetBytes - currentBytes - sectionOverhead;
  const repeat = Math.max(1, Math.floor(needed / paragraphBytes));
  const insertion = `<section class="section-card" id="field-notes">
      <h2>现场连续运行核对附录</h2>
      <h3>逐项记录</h3>
      ${paragraph.repeat(repeat)}
    </section>`;
  return html.replace("  </main>", `${insertion}\n  </main>`);
}

function indexPage(devices, pageCount) {
  const rows = devices
    .map(
      (device, index) => `<tr>
        <th scope="row" id="index-r${index + 1}">${escapeHtml(device.id)}</th>
        <td headers="index-r${index + 1} index-h2">${escapeHtml(device.model)}</td>
        <td headers="index-r${index + 1} index-h3">${escapeHtml(device.zone)}</td>
        <td headers="index-r${index + 1} index-h4"><a href="${device.path}">${escapeHtml(device.model)} 控制说明</a></td>
      </tr>`,
    )
    .join("\n");

  const main = `
    <article class="device-hero">
      <h1 id="overview">设备控制说明站</h1>
      <p>面向外部运维方的<strong>设备控制、参数对照与配置跳转</strong>资料。参数表按现场机型登记，操作前请以设备铭牌和当班交接记录复核。</p>
    </article>
    <section class="section-card" aria-labelledby="directory">
      <h2 id="directory">按现场机型查找</h2>
      <p>目录共登记<strong>${devices.length} 台</strong>设备。每台设备都有独立控制说明页和参数对照表。</p>
      <div class="table-scroll" role="region" aria-label="设备目录表" tabindex="0">
        <table class="overview-table" id="device-directory">
          <caption>现场设备目录</caption>
          <thead><tr><th scope="col" id="index-h2">型号</th><th scope="col" id="index-h3">区域</th><th scope="col" id="index-h4">控制说明页</th></tr></thead>
          <tbody>${rows}</tbody>
        </table>
      </div>
    </section>
    <section class="section-card" aria-labelledby="release-notes">
      <h2 id="release-notes">发布与核对说明</h2>
      <p>公开站点不提供调试映射，也不保留构建机路径。<em>参数表结构、分级标题与行内强调在清理后保持不变</em>。</p>
      <p><a href="/configuration.html#safety">查看公开配置说明</a> · <a href="/devices/device-001.html#params">抽查首台设备参数表</a></p>
    </section>`;

  return documentShell({
    title: "GSB 设备控制说明站",
    head: "",
    bodyAttrs: ' data-page-kind="index"',
    main,
    pageCount,
  });
}

function configurationPage(pageCount) {
  const rows = CONFIG_SECTIONS.map(
    (section, index) => `<tr>
      <th scope="row" id="config-r${index + 1}">${escapeHtml(section.title)}</th>
      <td headers="config-r${index + 1} config-h2">${escapeHtml(section.profile)}</td>
      <td headers="config-r${index + 1} config-h3"><a href="#${escapeAttr(section.id)}">${escapeHtml(section.summary)}</a></td>
    </tr>`,
  ).join("\n");
  const sections = CONFIG_SECTIONS.map(
    (section) => `<h3 id="${escapeAttr(section.id)}">${escapeHtml(section.title)}</h3>
      <p>${escapeHtml(section.summary)}配置前先确认<strong>设备编号、现场区域与固件版本</strong>一致，保存后执行一次<em>空载复核</em>。</p>`,
  ).join("\n");

  const main = `
    <article class="device-hero">
      <h1 id="overview">设备配置说明</h1>
      <p>本页汇总外部运维方可以使用的配置入口。各设备页的跳转目标均落在下列公开小节。</p>
    </article>
    <section class="section-card" aria-labelledby="config-index">
      <h2 id="config-index">配置索引</h2>
      <div class="table-scroll" role="region" aria-label="配置索引表" tabindex="0">
        <table class="overview-table" id="config-directory">
          <caption>公开配置条目</caption>
          <thead><tr><th scope="col" id="config-h1">配置项</th><th scope="col" id="config-h2">配置键</th><th scope="col" id="config-h3">公开说明</th></tr></thead>
          <tbody>${rows}</tbody>
        </table>
      </div>
    </section>
    <section class="section-card" aria-labelledby="config-sections">
      <h2 id="config-sections">逐项配置说明</h2>
      ${sections}
      <p><a href="/internal/preview/calibration.html#calibration" data-public-href="/configuration.html#calibration" data-internal-preview="true">内部标定预览的公开回退入口</a></p>
    </section>
    <section class="section-card" aria-labelledby="config-safety">
      <h2 id="config-safety">配置后的核对</h2>
      <p>配置完成后，回到设备页核对<strong>参数名、允许范围与现场实测</strong>三列。若参数表可读但跳转异常，应立即停止发布并重新执行整批处理。</p>
      <p><a href="/index.html#directory">返回设备目录</a> · <a href="/devices/device-001.html">抽查首台设备</a></p>
    </section>`;

  return documentShell({
    title: "设备配置说明 · GSB",
    head: `<style data-page-style>.device-hero h1 { max-width: 18ch; }</style>`,
    bodyAttrs: ' data-page-kind="configuration"',
    main,
    pageCount,
  });
}

async function walkFiles(directory, prefix = "") {
  const result = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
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

async function main() {
  const startedAt = Date.now();
  const { pages: pageCount } = parseArgs(process.argv.slice(2));
  const deviceCount = pageCount - 2;
  const devices = Array.from({ length: deviceCount }, (_, index) => deviceFor(index, deviceCount));

  await rm(DIST, { recursive: true, force: true });
  await mkdir(path.join(DIST, "assets"), { recursive: true });
  await mkdir(path.join(DIST, "devices"), { recursive: true });

  await Promise.all([
    esbuild({
      entryPoints: [path.join(ROOT, "src/client.ts")],
      outfile: path.join(DIST, "assets/device-console.js"),
      bundle: true,
      format: "iife",
      platform: "browser",
      target: ["es2020"],
      minify: true,
      sourcemap: true,
      legalComments: "none",
      logLevel: "silent",
    }),
    esbuild({
      entryPoints: [path.join(ROOT, "src/shared.css")],
      outfile: path.join(DIST, "assets/shared.css"),
      bundle: true,
      minify: true,
      sourcemap: true,
      legalComments: "none",
      external: ["/assets/wqy-microhei-subset.woff2"],
      logLevel: "silent",
    }),
  ]);

  const pageModels = [];
  const generatedPages = [];

  const indexHtml = padToTarget(indexPage(devices, pageCount), 10 * 1024, "设备目录");
  generatedPages.push({ path: "/index.html", html: indexHtml });

  const configHtml = padToTarget(configurationPage(pageCount), 12 * 1024, "配置说明");
  generatedPages.push({ path: "/configuration.html", html: configHtml });

  for (const device of devices) {
    const { html, targetBytes } = devicePage(device);
    generatedPages.push({
      path: device.path,
      html: padToTarget(html, targetBytes, `${device.model} ${device.id}`),
    });
  }

  for (const page of generatedPages) {
    await writeFile(path.join(DIST, page.path.slice(1)), page.html, "utf8");
    pageModels.push(extractPageModel(page.html, page.path));
  }

  await writeFile(
    path.join(DIST, "assets/public-mark.svg"),
    `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32" role="img" aria-label="公开核对标记"><rect width="32" height="32" rx="7" fill="#145c8e"/><path d="m9 17 4 4 10-11" fill="none" stroke="#fff" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/></svg>\n`,
    "utf8",
  );
  await copyFile(
    path.join(ROOT, "src/assets/wqy-microhei-subset.woff2"),
    path.join(DIST, "assets/wqy-microhei-subset.woff2"),
  );
  await writeFile(
    path.join(DIST, "assets/internal-preview.js"),
    `const preview = ${jsonForScript({
      buildRoot: `${BUILD_ROOT}/src/internal`,
      entry: `${INTERNAL_PREVIEW}#calibration`,
    })};\nwindow.__INTERNAL_PREVIEW__ = preview;\ndocument.documentElement.dataset.internalPreview = preview.entry;\n`,
    "utf8",
  );
  await writeFile(
    path.join(DIST, "assets/zero-reference.css"),
    ".zero-reference-only { color: #425466; }\n",
    "utf8",
  );
  await writeFile(
    path.join(DIST, "assets/unlisted-notes.txt"),
    "零引用且未纳入公开范围声明的构建备注，不应出现在公开目录。\n",
    "utf8",
  );
  const filesBeforeManifest = await walkFiles(DIST);
  const manifest = {
    schemaVersion: 1,
    generatedAt: new Date().toISOString(),
    buildRoot: BUILD_ROOT,
    pageCount,
    deviceCount,
    sourceMaps: filesBeforeManifest
      .filter((file) => file.path.endsWith(".map"))
      .map((file) => ({ path: file.path, size: file.size })),
    internalPreviewResources: [INTERNAL_PREVIEW, "/assets/internal-preview.js"],
    sources: [
      `${BUILD_ROOT}/src/client.ts`,
      `${BUILD_ROOT}/src/shared.css`,
      `${BUILD_ROOT}/src/internal-preview.ts`,
    ],
    resources: filesBeforeManifest.map((file) => ({ path: file.path, size: file.size })),
    pages: pageModels,
  };
  await writeFile(path.join(DIST, "build-manifest.json"), `${JSON.stringify(manifest, null, 2)}\n`, "utf8");

  const files = await walkFiles(DIST);
  const htmlFiles = files.filter((file) => file.path.endsWith(".html") && !file.path.startsWith("/internal/"));
  const sizes = await Promise.all(htmlFiles.map(async (file) => (await stat(file.absolute)).size));
  const totalBytes = (await Promise.all(files.map(async (file) => (await stat(file.absolute)).size))).reduce(
    (sum, size) => sum + size,
    0,
  );

  const summary = {
    pageCount,
    htmlRecords: files.filter((file) => file.path.endsWith(".html")).length,
    publicPageCount: htmlFiles.length,
    minPageBytes: Math.min(...sizes),
    maxPageBytes: Math.max(...sizes),
    totalBytes,
    sourceMapCount: files.filter((file) => file.path.endsWith(".map")).length,
    buildDurationMs: Date.now() - startedAt,
  };
  await writeFile(
    path.join(ROOT, "artifacts/build-summary.json"),
    `${JSON.stringify(summary, null, 2)}\n`,
    "utf8",
  );
  console.log(JSON.stringify(summary));
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
