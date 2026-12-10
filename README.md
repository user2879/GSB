# GSB 设备控制说明站出站流水线

面向外部运维方的设备控制说明站，包含设备控制页、参数对照表、分级标题、行内强调和配置跳转，并在发布前完成整批公开面判定、DOM 级清理、只读发布和 Chromium 双视口核验。

## 快速运行

```bash
npm install
npm run build:80      # 构建 80 个公开 HTML 页及内部调试产物
npm run publish       # 判定并生成可公开托管的 public/
npm run verify        # 1366×768 与 480×900 的真实 Chromium 验收
npm run serve         # http://127.0.0.1:4173/ 只读静态托管 public/
```

页面规模可选 80 至 200 页：

```bash
npm run build:200
npm run publish
npm run verify

# 或
npm run build -- --pages 128
```

完整验收会依次跑单元测试、80 页批次、200 页批次和两档浏览器核验：

```bash
npm test
```

## 产物

- `dist/`：完整生产构建，供审计。内含公开页面与资源、两张 Source Map、`build-manifest.json`、内部预览地址和被引用的内部脚本。
- `public/`：经过公开面判定的只读托管目录。不含 `.map`、构建清单、内部预览脚本、未定范围资源或构建机绝对路径。
- `artifacts/public-surface-report.json`：逐资源判定、暴露类别、引用页面、暴露来源页面、实际 HTTP 状态、公开面复核和性能指标。
- `artifacts/public-surface-diff.json`：本次与上一次判定的逐资源差异。
- `artifacts/browser-verification.json`：两视口逐页语义比对、跳转目标、点击跳转和资源请求结果。
- `artifacts/acceptance-report.json`：80/200 两档完整验收汇总。
- `artifacts/render-*.png`：桌面、窄屏和参数表视口截图。

## 逐资源判定

判定基于静态服务上的真实 HTTP 取得关系建图，不按文件名或目录前缀猜来源。HTML、CSS、JS 的 `href`、`src`、`url()`、`@import` 与 `sourceMappingURL` 都会进入引用图；CSS/JS 再沿调试声明继续追溯。对每个资源输出：

- `path`、`bytes`、`exists`、`actualStatus`
- `referencedBy`：实际引用该资源的全部页面，包含共享样式/脚本的完整页面列表
- `sourcePages`：暴露来源页面；页面自身的文档内联暴露会把该页也列为来源
- `exposureCategories`：暴露类别
- `decision`：`release` 或 `sanitize`
- `foundVia`、`referenceKinds`、`publication`

暴露类别：

- `debug-map`：公开可取得的 Source Map。
- `source-recoverable`：脚本或样式通过 Source Map 可还原未压缩源码。
- `inline-internal-address`：文档、内联脚本或内联样式含构建机绝对目录或内部预览地址。
- `internal-resource-reference`：公开页直接引用内部资源。
- `embedded-internal-address`：外部文本资源自身包含内部地址。
- `internal-preview`：范围声明标记为内部预览或调试资料。
- `unscoped-resource`：未出现在范围声明中的资源，默认收敛。

发布范围由 `config/release-scope.json` 维护。`publicPatterns` 之外或同时命中 `internalPatterns` 的资源默认 `sanitize`；`.map` 一律不进入公开目录；所有资源都保留判定记录，包括零引用资源、仅由调试声明指向的映射和缺失的内部目标。

## 清理方式

HTML 使用 parse5 的 DOM 树修补，而不是整段删除或字符串截断：

- Source Map 注释从公开脚本和样式中移除，映射文件不复制。
- 内部链接优先使用 `data-public-href` 的公开回退目标；没有回退时不保留失效的内部 `href`。
- 内部脚本、内部样式链接从 DOM 节点移除；必要的外部共享样式和脚本保留并只清理调试注释。
- 内联样式中的内部 `url()` 替换为公开本地标记图，其余声明不变。
- 内联脚本中的构建根替换为站内根路径，内部预览地址替换为公开配置入口。
- 标题、`strong`/`em`、表格 caption/thead/tbody、`scope`、`rowSpan`/`colSpan`、`headers` 与单元格顺序全部保留。
- 合法数值、机型参数和公开配置路径不参与内部地址判定。

发布判定和清理结果会再次经公开 HTTP 服务检查：映射请求命中、文档/内联脚本/内联样式内部地址命中、调试注释命中均为 0，并复核页数与单页大小。

## 清单查询与版本比较

按暴露类别和放行状态取回资源：

```bash
npm run report -- --category debug-map --decision sanitize
npm run report -- --category source-recoverable --decision sanitize
npm run report -- --decision release
```

与上一次发布判定逐资源比较：

```bash
npm run report -- diff --baseline artifacts/scale-80-public-surface-report.json
```

输出明确区分：

- `addedObtainableResources`：本次新增的可取得资源
- `sanitizeToRelease`：从需收敛变为放行
- `releaseToSanitize`：从放行变为需收敛
- `removedResources`：基线存在、本次已移除

比较键为资源路径与判定/暴露结论，不依赖全部中间明细。

## 最终验收结果

`npm test` 当前通过。关键结果写入 `artifacts/acceptance-report.json`：

| 规模 | 批处理耗时 | 峰值 RSS | 单页平均耗时 | 公开映射命中 | 内部地址命中 | 浏览器错配 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 80 页 | 1.483 s | 161.2 MiB | 18.54 ms | 0 | 0 | 0 |
| 200 页 | 2.855 s | 165.9 MiB | 14.28 ms | 0 | 0 | 0 |

- 两档均满足 24 s / 300 MiB，也同时满足 15 s / 420 MiB。
- 200 页相对 80 页的单页平均处理耗时比为 `0.770`，低于 `1.50` 上限。
- 80 页检查 160 个视口页面、2,104 条链接；200 页检查 400 个视口页面、5,284 条链接。错配、漏绘、隐藏语义元素、表格溢出、页面异常和映射请求均为 0。
- 单页大小范围：80 页 8,652–409,528 B；200 页 8,653–409,542 B。公开产物分别约 2.1 MiB 与 4.75 MiB。
- 需收敛资源全部带暴露类别与来源页面证据；80 页覆盖 35/35，200 页覆盖 73/73；来源关系核验覆盖 846/846 与 2,125/2,125。

## 边界形态

构建样本特意覆盖并在 `evidence` 中逐项断言：

- 零引用样式 `/assets/zero-reference.css`。
- 未纳入范围声明的零引用资源 `/assets/unlisted-notes.txt`。
- 仅由 `sourceMappingURL` 指向的 JS/CSS 映射。
- 被所有页面共享引用的 `/assets/shared.css` 与 `/assets/device-console.js`。
- 同一页的内联脚本与外部 `/assets/internal-preview.js` 同时指向内部预览地址。
- 公开回退链接、内联绝对目录、内部预览地址与缺失的内部预览目标。

中文显示使用 35 KiB 的站内 WOFF2 字符子集，不依赖运行机器是否安装中文字体。若 Chromium 不在 Playwright 默认缓存中，可设置 `CHROME_PATH` 指向本地 Chromium/Chrome 可执行文件。
