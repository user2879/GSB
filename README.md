# 石窟寺题记公开注释页

面向石窟寺数字化小组的 TypeScript + React + Vite 工程，包含两个同源静态入口：

- 对外只读浏览页：`index.html`，本地静态托管后访问 `/`。
- 管理员核对台：`admin.html`，托管后访问 `/admin.html`，用于按题记编号核查预览权限、正文与来源归属，以及保存本机核对队列。

工程内置确定性语料生成器，生成 560 条题记（要求区间为 300–700 条），每条源片段约 1.26–4.68 KiB（要求 0.5–16 KiB）。语料覆盖空正文、单行释文、无来源链接、同一链接被 54 条和 36 条题记复用、未登记主机、协议相对地址、大小写变形、字符实体变形、重复声明、无预览、预览受限，以及预览文档中的脚本、表单、事件属性、弹窗和父页写入片段。

## 快速运行

```bash
npm install
npm run build
npm run serve
```

打开：

- 公开页：<http://127.0.0.1:4173/>
- 管理员台：<http://127.0.0.1:4173/admin.html>

`npm run serve` 是只读静态服务器，带正确 MIME、CSP、`X-Content-Type-Options` 等响应头。若默认端口 4173 已被占用，可使用 `PORT=4181 npm run serve` 并访问终端打印的端口。也可以使用任意静态服务器托管 `dist/`，例如 `npx vite preview`。

## 常用命令

```bash
npm run gen:corpus     # 重新生成 data/ 下的确定性原始语料、主机清单、范围声明和 SVG 原件
npm run prepare:data   # 用同一套策略生成 public/data 安全数据集并复制公开资源
npm run typecheck      # TypeScript 严格检查
npm test               # Vitest 策略与语料契约测试
npm run build          # 生成语料、归一化数据、类型检查并构建 dist/（关闭 sourcemap）
npm run audit:release  # 审计 dist/ 的调试映射、内部标记、公开资源哈希和首屏体积
npm run verify:browser # 启动 Chromium，双视口遍历全部 560 条并输出 reports/browser-verification.json
npm run verify:layout  # 双视口抽样展开，校验当前题记开关仍在视口且纵向位移为 0
npm run verify         # 测试 + 构建 + 发布审计 + 全量浏览器验收 + 行稳定性验收
```

浏览器验收脚本会自动寻找 Playwright Chromium 或系统 Chromium；如浏览器缺少系统库，可设置 `CHROME_PATH`。本环境使用本机 Playwright Chromium 1255 与随邻接环境提供的 Chromium 运行库。

## 数据与目录

- `data/inscriptions.source.jsonl`：560 条原始稿件片段，包含不统一写法和边界样本。
- `data/host-allowlist.json`：6 家合作机构登记主机，仅允许精确匹配的小写 `https` 主机。
- `data/preview-scope.json`：业务侧内部预览范围声明，包含 40 个公开 SVG 原件和 16 个内部/调试范围资源。
- `resources/illustrations/`：40 个确定性 SVG 示意原件。
- `scripts/generate-corpus.mjs`：确定性生成上述输入。
- `scripts/prepare-data.ts`：读取原始资料，执行链接与预览策略，产出前端数据集。
- `src/domain/security.ts`：链接准入、预览判定、安全块提取和权限结论的唯一策略实现。
- `src/public/`：对外只读 React 页面。
- `src/admin/`：管理员编号核查、核对队列和发布范围页。
- `scripts/audit-release.mjs`：公开产物边界审计。
- `scripts/verify-browser.mjs`：1440×900 与 390×844 双视口全量浏览器验收。
- `scripts/verify-row-stability.mjs`：展开前后当前开关与卡片头部位置检查。
- `reports/`：数据准备、生成摘要、产物审计、浏览器验收和行稳定性报告。

## 安全模型

公开运行时不接收原始预览 HTML，也不使用 `iframe`、`srcdoc`、`dangerouslySetInnerHTML` 或 `eval`。构建期策略把预览文档转换为有限的 `heading / paragraph / list / figure` 结构：

- 文本由 React 文本节点渲染，自动转义。
- 图片只允许范围声明中的 `/assets/illustrations/*.svg`，并在构建期校验 SHA-256。
- `<script>`、`<form>`、事件属性、`javascript:`、`window.open`、`document.write`、父页/顶层跳转片段只作为证据计数并被移除。
- 内部范围预览判定为 `restricted`，公开页只显示“存在预览但受限未呈现”的结论和原因，不输出内部地址或资源 ID。
- 原始无预览文档判定为 `absent`，与 `restricted` 是不同状态。
- 来源链接只接受 `https://` 且主机与登记清单精确匹配；协议相对、大小写变形、实体编码、重复声明和未登记主机均不生成 `href`，页面只展示阻断原因与原始声明文本。
- 构建配置显式关闭 sourcemap；发布审计确认 `dist/` 中 `.map`、`sourceMappingURL`、`sourcesContent`、构建机目录、`/internal-preview/` 和内部预览条目标识均为 0。

页面还通过 HTML CSP meta 与静态服务器响应头限制脚本、样式、图片、连接、表单和基础路径。

## 性能与布局

- 最终 `npm run verify` 中，发布审计按 `index.html` 初始引用统计公开入口 JS+CSS 实体为 175,428 字节（171.32 KiB）；浏览器 Resource Timing 传输观测为 176,628 字节（172.49 KiB，含响应开销），满足 ≤480 KiB 组合。
- 语料 JSON 作为数据资源按需获取，不打入首屏脚本；列表分页为每页 20 条，全部 560 条仍可通过分页和检索访问。
- 双视口全量验收测得导航开始到首张题记可交互最大 713.8 ms（桌面 713.8 ms、移动 611.3 ms）；两视口 CLS 最大 0.02244；浏览器内展开至面板可见 P95 最大 10.7 ms（桌面 10.7 ms、移动 10.0 ms；Playwright 驱动点击到 `waitForSelector` 的 P95 最大 118.2 ms），同时满足第 6、7 项的第一档组合。
- 图片声明宽高并使用本地 SVG，避免加载引起的布局位移；预览在当前题记卡片内部向下展开，不替换正文或窟龛信息，也不自动滚动或改变顶层地址。
- `npm run verify:layout` 覆盖 14 个场景（两视口各 6 个边界编号与第 28 页 `TJ-0541`），展开前后开关与卡片头部纵向位移均为 0，展开后开关底边仍在视口内，`reports/row-stability.json` 为 `passed: true`。

最新机器验收结果见 `docs/VERIFICATION.md`、`reports/browser-verification.json`、`reports/public-artifact-audit.json`、`reports/data-preparation.json` 和 `reports/row-stability.json`。

## 管理员核查口径

管理员台按编号显示：

- 公开页实际正文长度、窟号/龛位、来源 `href` 与预览决策。
- 正文归属机构、校对责任组、报送机构、批次和接收时间。
- 来源登记主机、登记机构、原始声明值、重复声明和导航权限。
- 预览 `absent / restricted / allowed` 结论、原因码、危险信号计数和七项权限矩阵。
- 核对队列的状态与备注仅写入当前浏览器 `localStorage`，可导出 JSON，不修改公开只读数据集。
