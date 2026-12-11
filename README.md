# 区级合唱团联盟共享谱页

只读谱务预览与公开发布站点。项目由 Vite + TypeScript 构建，使用 DOMPurify 与本地策略层净化片段，并在构建期和真实浏览器中核验附件归属、可见文字、安全边界和公开面收敛。

## 页面与产物

- `/preview/`：谱务编辑只读复核页，逐条显示净化结果、拒绝原因和附件核对结论。
- `/share/`：对外分享页，支持按分团、声部标记及图注/可见文字关键词筛选已发布片段。
- `/`：分享入口。公开构建会将其直接指向分享页 HTML。
- `dist/`：包含预览页与分享页的完整产物。
- `dist-public/`：只包含公开分享页、数据、字体和媒体的发布产物。

公开分享页不链接预览路由；`dist-public` 中也不存在预览入口、调试映射或构建机路径。

## 快速开始

```bash
npm install
npm test
npm run build
npm run verify:browser
npm run build:public
```

本地托管产物：

```bash
# 完整产物，访问 /preview/ 与 /share/
DIST_DIR=dist PORT=4173 node scripts/serve.mjs

# 公开产物，访问 / 或 /share/
DIST_DIR=dist-public PORT=4174 node scripts/serve.mjs
```

`npm run verify:browser` 会自动发现本机 Chromium，也可通过 `CHROMIUM_PATH` 指定可执行文件。浏览器验收需要 Playwright 与 Chromium；Linux 下缺失运行库时可将它们放入被忽略的 `.browser-libs/lib` 目录。

## 输入数据契约

- `data/host-allowlist.json`：允许显示和下载的外部主机精确清单，支持 `{ "hosts": [...] }` 或字符串数组。
- `data/fragment-corpus.json`：400–800 条原始片段，每条包含 `id`、`order`、`branchId`、`branchName`、`html`，UTF-8 源大小必须为 1–24 KiB。
- `data/declarations.json`：各分团逐条声明，包含期望状态、可见文字、图注、声部、附件目标与显示名、图注链接文字及行内结构计数。
- `public/data/scorebook.json`：构建期生成的共享清单；只含已发布片段的净化 HTML，拒绝项仅保留编号、顺序和不含目标的拒绝说明。

也可通过 `FRAGMENTS_FILE`、`DECLARATIONS_FILE`、`ALLOWLIST_FILE`、`SCOREBOOK_OUTPUT` 和 `SCOREBOOK_REPORT` 覆盖默认输入输出路径。

## 净化与归属策略

1. 原始片段先在惰性 `<template>` 中预检，脚本、事件处理器、表单、框架、危险嵌入、SVG `foreignObject`、危险 CSS、未知协议和清单外主机直接拒绝。
2. 通过预检的内容再交给 DOMPurify，并使用标签、属性和 URI 白名单做二次收敛。
3. 相对地址固定按页面根地址解析，不随当前路由变化；协议相对地址保留其协议相对语义。重复属性遵循浏览器解析的“首个声明生效”语义。
4. 附件入口支持普通链接、`download`/`rel=enclosure`、音频元素、内联音频 data URI 和 SVG 内链接。每个入口获得片段命名空间内的稳定 ID，并记录解析后的目标键。
5. 片段内 ID 会被命名空间化；内部锚点只允许指向本片段中实际存在的 ID，避免载入时跳到页面其他位置。
6. 构建期逐条比对声明，运行期再次净化并审计 DOM。任何脚本信号、清单外请求、附件错配、行内结构或声部标记丢失都会使验收失败。
7. 拒绝片段仍占据原顺序位置，以“片段编号 + 不可点击说明”呈现；合法片段不会被同批对抗内容连带移除。

## 验收结果

当前语料为 480 条：440 条已发布、40 条按策略拒绝；源片段大小 1026–24560 B。

| 指标 | 结果 |
| --- | --- |
| 可见文字一致率 | 100.00% |
| 附件目标错配 | 0 |
| 图注/声部/附件保留率 | 100.00% |
| 行内结构、声部标记、附件归属不一致 | 0 |
| 拒绝项可点击目标 / 被拒编号进入附件 | 0 / 0 |
| 脚本执行信号 / CSP 违规 / 清单外请求 | 0 / 0 / 0 |
| 预览与分享附件目标差异 | 0 |
| 组合构建首屏 JS+CSS | 71.1 KiB（gzip 约 25.4 KiB） |
| 公开构建首屏 JS+CSS | 70.1 KiB（gzip 约 25.0 KiB） |
| 呈现 P95 | 0.30 ms @1366×768；0.20 ms @480×900 |
| 窄屏 P95 相对增幅 | -33.3% |
| CLS / 已呈现片段位置偏移 | 0.0000 / 0 px |
| Source map / 构建机目录 / 源文件路径 / 调试材料命中 | 0 / 0 / 0 / 0 |

详细证据位于：

- `reports/corpus-build-report.json`
- `reports/release-audit.json` 与 `reports/release-audit.md`
- `reports/release-audit-public.json` 与 `reports/release-audit-public.md`
- `reports/browser-verification.json` 与 `reports/browser-verification.md`
- 两种视口截图：`reports/preview-1366x768.png`、`reports/share-1366x768.png`、`reports/share-480x900.png`

## 重新生成演示语料

```bash
npm run gen:corpus
npm run prepare:data
```

生成器会重建数据、附件媒体和声明文件；`prepare:data` 会重新执行全部构建期核验。若替换为外部语料，请保持上述 JSON 契约不变。
