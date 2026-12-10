# GSB 地图注释弹窗 · 安全渲染组件与发布范围核对 — 交付说明

本工程交付两件可在本机直接复现的能力：

1. **注释渲染组件**：把标注语料中的富文本批注经“容错解析 → 标签/属性白名单 IR → 真实 DOM API 挂载”
   安全渲染进地图协作站弹窗，合法排版 100% 保留、可见文字 100% 逐字一致、脚本执行事件为 0；
2. **发布范围核对能力**：对真实 Vite 公开产物 `dist/` 做文件系统扫描，核对内部调试路径/内部主机/
   联调接口/调试入口与 sourcemap 暴露、入口资源完整性、产物体积，并产出资料员可直接使用的核对报告。

一键验收：`npm run verify`（约 3 分钟，含真实 Chromium 全套 5 个规格，末尾汇总
`reports/verification-report.json` / `.md`，任一闸门失败即非零退出）。

## 一、最近一次全量验收结论（真实浏览器 + 真实构建产物）

`npm run verify` 9 个阶段全部通过、21 项闸门全部 ✅、Playwright `5 passed`（`unexpected=0`）。

| 业务要求 | 阈值 | 实测 | 证据报告 |
| --- | --- | --- | --- |
| 语料规模 | ≥ 400 条 | **584 条**（合法 120 / 混合 120 / 对抗与图标矩阵 344） | `reports/corpus-metrics.json` |
| 批注触发脚本执行事件 | = 0 | **0**（dialog/console 金丝雀/pageerror/全局金丝雀/内容根 SCRIPT 插入/内容侧 eval·Function 全 0） | `reports/browser-security-metrics.json` |
| 非白名单主机网络请求 | = 0 | **0**（`illegalHosts=[]`、路由拦截 `blockedByRoute=[]`；仅 3 个白名单主机被请求） | 同上 |
| 合法结构保留率 | ≥ 95% | **100%（1114/1114）**：加粗 287、链接 291、白名单图标 258、有序列表 157、无序列表 121 | `reports/corpus-metrics.json`、浏览器报告 `metrics` |
| 可见文字逐字一致率 | ≥ 99% | **100.000%**（LCS 字符口径；逐条完全一致 **584/584**） | 同上 |
| 图标决策确定性 | 全部“显示/占位” | 390 条：**258 显示 / 132 占位，标注错配 0** | `reports/browser-security-metrics.json` |
| 200 窗口 P95（保留率 100% ≥ 97%，适用 ≤50 ms 严档） | ≤ 50 ms | 内核批量 P95 **0.305 ms**、页面指标 UI P95 **0.2 ms**、逐条提交到弹窗可读实测 P95 **0.5 ms**（全量 584 逐条 P95 0.9 ms） | `reports/browser-performance.json` |
| 公开产物内部暴露 | = 0 | **`exposedCount=0`**；`dist/` 6 个文件共 **0.72 MiB**（限 40 MiB） | `reports/release-scope-report.md` |
| 公开站点资源完整 | 脚本/样式/图标可用 | 入口 JS/CSS/favicon 全部 `ok`；浏览器侧 200 且无 4xx/5xx；白名单图标 `naturalWidth>0` | `reports/browser-release-check.json` |
| 顺序/位置无关与批量一致 | 稳定一致 | 前 200 条在 正序/逆序/两种固定洗牌 下弹窗文字与结构类别完全一致，且与 200 窗口 IR 签名一致 | `e2e/popup.spec.ts` 第 3 个规格 |

性能分档在汇总脚本中按实测保留率自动选择：`retention ≥ 0.97 → P95 ≤ 50 ms`；
`0.95 ≤ retention < 0.96 → P95 ≤ 60 ms`；低于 0.95 直接判失败。本语料保留率 100%，走严档。

## 二、目录与材料

- `import/comments.corpus.json`：584 条批注语料（含 `source` 富文本、`legalStructures` 合法结构标注、
  `icons` 图标条目与 `expected` 决策、`expectedVisibleText` 逐字基准、`attackTags` 对抗手法标签）。
- `import/icon-whitelist.json`：3 个精确白名单主机
  `icon.survey-field.example`、`assets.collab-map.example`、`icons.geoinfo.example`。
- `import/release-scope-policy.json`：发布核对策略（禁用路径段、四类内部签名、文本扩展名、40 MiB 上限）。
- `import/legacy/`：整改前故障快照（`innerHTML` 危险写法、把 `debug.html` 纳入公开输入的旧构建配置、
  旧产物内部引用清单），作为核对特征来源与整改对照，**不进入任何构建图**。
- `scripts/generate-corpus.mjs`：固定种子 `20261210` 的确定性语料生成器，字节级幂等
  （重跑前后 `sha256` 一致）。
- `src/core/`：与框架无关的安全内核（`html-parse.ts` 容错分词树、`sanitize.ts` 白名单 IR、
  `host-policy.ts` 主机精确策略、`dom-render.ts` DOM API 挂载、`metrics.ts` 同构签名与指标）。
- `src/app/`：地图站页面、弹窗控制器、200 窗口基准、数据加载。
- `index.html` + `src/styles.css`：公开站点入口与样式；`vite.config.public.ts` 仅以 `index.html` 为入口、
  `base:'./'`、关闭 sourcemap，产物输出 `dist/`。
- `debug.html` + `src/debug/main.ts` + `src/internal/debug/` + `vite.config.debug.ts`：内部调试入口，
  只构建到 `dist-debug/`，公开构建图不可达。
- `tests/`：Vitest 50 个单元测试（主机策略 23、净化 22、语料指标 5）。
- `e2e/popup.spec.ts` + `e2e/fixtures/icon-ok.png`：真实 Chromium 5 规格；`playwright.config.ts`。
- `scripts/audit-corpus.ts`、`scripts/audit-release.mjs`、`scripts/verify-all.mjs`：审计与总编排。
- `public/data/*.json`：`import/` 权威数据的同步副本，构建时进入 `dist/data/`，站点离线可用。

> 材料来源说明：本反馈工作区的平台基线最初只包含任务书 `README.md`，导入目录实体在本机与远端记录分支中
> 均不存在。为满足任务规格，已按任务书描述用固定种子生成器在 `import/` 重建了完整三类材料
> （≥400 条、合法排版/变形嵌套/属性表达式/主机矩阵对抗样本、白名单、发布策略与 legacy 证据），
> 并由同一套验收脚本与真实浏览器对这些本地文件出具全部数字；任何时候都可用
> `npm run gen:corpus && npm run sync:data` 原样复现语料。

## 三、安全设计要点（为什么脚本不可能被执行、合法内容不会被整段清掉）

- **绝不把批注 HTML 交给 `innerHTML`**：先由容错扫描器建成树，再递归转换为只含白名单标签的 IR；
  最终用 `createElement` / `createTextNode` / `setAttribute` 挂载，文本节点天然不解析标记。
- **标签白名单**：仅 `p, br, div, span, strong/b, em/i, ul, ol, li, a, img`；`b→strong`、`i→em` 归一。
  `script/style/svg/iframe/object/embed/form/meta/base/link` 及一切变形/未知标签一律**解包保留内部文字**，
  不产生可执行节点，因此“被拦截的结构”不会以整段丢弃处理。
- **属性白名单**：IR 只保留链接 `href`（经 `isSafeLinkHref` 校验，仅 http/https/mailto/站内相对，
  拒绝 `javascript:/data:/vbscript:`）、图片 `src/alt` 与图标状态属性；所有事件属性、`style`、
  `data-*`、`srcset` 等在转换阶段即被丢弃。危险链接去掉 `<a>` 外壳但保留链接文字。
- **图标主机精确边界**：小写 hostname 与白名单全等才生成真实 `<img src>`；拒绝非 http(s) 协议、
  userinfo、显式非默认端口、子域、同形近似主机、尾随点、畸形地址。白名单外只生成**无 `src` 的内联 SVG
  占位元素**，浏览器不会对该主机发起任何请求。语料 390 个图标条目全部得到确定的 show/placeholder 结论。
- **纯函数、无共享状态**：`sanitizeComment(source, hosts)` 与渲染不依赖调用顺序、地图位置或同批其他批注；
  每次打开先 `replaceChildren()` 再挂载，保证逐条与批量、任意排列结果稳定一致。
- **深度保护**：解析/转换设 256 层深度上限，超深输入退化为纯文本，避免栈溢出且文字不丢。

## 四、运行与复现

```bash
# 本机 Node 为用户态安装（如 PATH 中没有 node）：
export PATH=/home/zsl/.local/bin:$PATH
cd /home/zsl/feedback/uidfc5909d3-default-1

npm install            # 依赖已安装；package-lock.json 锁定
npm run verify         # 一键全流程：生成语料→类型→单测→语料审计→构建→核对器自检→发布核对→Chromium E2E→汇总

# 或分步：
npm run gen:corpus && npm run sync:data
npm run typecheck
npm run test:unit
npm run audit:corpus   # 产出 reports/corpus-metrics.json（不达标退出 1）
npm run build          # 产出 dist/（约 0.72 MiB）
npm run audit:self-test
npm run audit:release  # 产出 reports/release-scope-report.json/.md（有泄漏退出 1，绝不谎报已排除）
npm run e2e            # 真实 Chromium 5 规格，产出 reports/browser-*.json 与 reports/playwright-results.json

# 人工查看站点：
npm run preview        # http://127.0.0.1:4173/ （服务 dist 公开产物）

# 内部调试入口隔离验证（只写 dist-debug，不污染 dist）：
npm run build:debug-entry
node scripts/audit-release.mjs --dist dist-debug   # 应识别出 10 条内部暴露并退出 1
```

### 无 sudo WSL 的 Chromium 运行库

Playwright 1.65 自带的 Chromium headless shell 缺少 `libnspr4/libnss3/libnssutil3/libasound2`。
已用 `apt-get download` + `dpkg-deb -x` 把 Ubuntu 22.04 的这些库解压到
`.browser-libs/root/usr/lib/x86_64-linux-gnu/`，并在 `playwright.config.ts` 的
`use.launchOptions.env.LD_LIBRARY_PATH` 中注入该目录，因此直接 `npm run e2e` / `npm run verify`
无需手工设置环境变量。浏览器二进制位于 Playwright 缓存
`~/.cache/ms-playwright/chromium_headless_shell-1255`（软链到反馈运行时 HOME 缓存）。

无头 Chromium 默认不含中文字形，截图里中文会显示为豆腐块（不影响任何基于 DOM `textContent`
的指标与断言）。已用用户态方式安装文泉驿微米黑（`fonts-wqy-microhei` 的 ttc 放入当前
`HOME/.local/share/fonts` 与 `/home/zsl/.local/share/fonts` 并 `fc-cache`）；
`.browser-libs/fonts-root/` 保留了解压后的字体包。安装后真实浏览器截图中文渲染正常，
视觉样例见 `artifacts/popup-legal.png`（合法 C0002：加粗/链接/有序列表/白名单图标）与
`artifacts/popup-adversarial.png`（混合对抗 C0126：同条白名单图标正常显示、近似主机图标占位）。

### 浏览器验收方法学（如何保证结论可信）

- 每个测试用 `page.addInitScript` 在文档起点安装探针：内容根内 SCRIPT 节点插入计数（MutationObserver）、
  `window.eval`/`Function` 包装计数，并按调用栈把 Playwright `UtilityScript` 评估桥接流量单列为
  `harnessEvalCalls`（最近一轮 1172 次，恰等于 `page.evaluate` 次数，证明探针存活且未被计入安全事件）；
  同时监听 `dialog`、`console` 金丝雀、`pageerror`、`__GSBX*` 全局变量。
- `context.route('**/*')` 对同源请求放行；对 3 个白名单主机用本地真实 PNG
  `e2e/fixtures/icon-ok.png`（合法 32×32 PNG）兑现响应以验证 `<img>` 真实加载（`complete && naturalWidth>0`）；
  对任何其他外部主机记录 URL 并 `abort`，从而把“非白名单请求”变成确定性的测试断言。
- 指标计算直接复用 `src/core/metrics.ts`：保留率按语料 `legalStructures` 标注逐一贪心匹配；
  字面一致率用 LCS 字符匹配并统计逐条全等；图标按语料标注顺序与真实 DOM 签名台账对位。

> 环境边界说明：白名单主机是任务给定的 `.example` 保留域，公网不存在真实图标服务；
> 因此“白名单图标正常显示”由上述本地 PNG 路由在真实 Chromium 中确定性验证。
> 若脱离 Playwright 直接用 `npm run preview` 人工浏览，白名单图标会因公网无此主机而触发 img error
> 退化为 `gsb-icon-broken` 样式，这是缺少真实图标主机所致，不影响主机精确策略与自动化验收结论；
> 白名单外图标在任何情况下都只渲染占位、不发请求。

## 五、公开发布范围核对结果（资料员一次核对）

`reports/release-scope-report.md` 由 `scripts/audit-release.mjs` 对**真实 `dist/`** 扫描生成，包含：

- 参与发布批注：**584 条**（200 条批量窗口；分类与图标计数如上）。
- 公开产物实际引用资源范围：`index.html`、`assets/main-*.js`、`assets/main-*.css`、
  `favicon.svg`、`data/comments.corpus.json`、`data/icon-whitelist.json` 共 6 个文件；
  入口三处引用（JS/CSS/favicon）均存在且非空。
- 产物文本中出现的外部主机：3 个图标白名单主机（`icon-whitelist-host` 分类，浏览器实际请求并被测试兑现）；
  其余主机（含 `evil.example`、`icon.survey-field.example.evil.com`、`icon.survey-field.example.com`、
  `a.icon.survey-field.example` 等同形/子域/近似样本）只作为批注数据文本或占位元素的 `data-icon-url`
  存在，**不会被请求**。
- 被排除的内部材料类别及扫描命中均为 0：内部调试材料路径（`/internal-debug/...`、`dist-debug`、
  `node_modules` 路径段）、内部主机地址（`map-debug.internal.survey.local`、
  `debug-gateway.internal.survey.local`、`10.20.30.40`）、内部联调接口入口
  （`/api/internal/debug/*`、`ws://...:9100`）、内部调试页面/sourcemap 入口
  （`debug.html`、`sourceMappingURL=`、`__GSB_INTERNAL_DEBUG__`）。
- 核对器不是“恒通过”：`--self-test` 在 `tests/fixtures/fake-dist-leak/` 故意泄漏夹具上识别出 10 条；
  对 `dist-debug` 扫描同样报 10 条并退出 1。若真实产物仍有可取用内部路径，报告 `passed=false` 且退出码 1，
  绝不会在产物仍含泄漏时报告“已排除”。

## 六、需求逐条映射

1. ≥400 条对抗语料批量进入弹窗、脚本执行 0、无非法主机请求，且任意单条/任意顺序成立：
   E2E 规格 1 对全部 584 条逐条在真实 Chromium 打开并汇总所有执行通道与网络台账（全 0）；
   规格 5 对 8 类高危手法代表条目使用独立上下文/独立页面复验；渲染内核为纯函数，规格 3 覆盖多种排列。
2. 合法结构保留率 ≥95%、拦截不整段丢弃、保留结构单独核验无执行：实测 100%（1114/1114）；
   未知/危险标签解包留文；每个保留结构都来自同一无脚本 IR→DOM 路径，规格 1 的执行探针覆盖全部条目。
3. 可见文字逐字一致 ≥99%：实测 LCS 100%、逐条 584/584 完全相等；被移除的只有不安全标记本身，
   正文/链接文字/列表条目文字经 `textContent` 与 `textOf` 双重口径核对，对抗整段不可用时其文字仍保留。
4. 200 窗口 P95 分档达标：保留率 100% 适用严档 50 ms，三个口径 P95 均 ≤1.1 ms；性能窗口内安全事件 0、
   字面一致率由全量报告维持 100%。
5. 公开产物范围核对内部暴露 0、资源完整、公开产物能正常显示合法内容：`audit-release` + E2E 规格 4
   双重扫描与真实加载断言；`dist/` 0.72 MiB ≤ 40 MiB。
6. 图标主机精确匹配与两种确定结果：`host-policy.ts` 单测 23 例 + 语料 390 图标台账 0 错配 +
   E2E 白名单 PNG `naturalWidth>0` 与近似主机占位且零请求（示例
   `icon.survey-field.example.evil.com`）。
7. 呈现稳定性与顺序/批量一致：E2E 规格 3 对前 200 条×4 种顺序比较可见文字与排序后的结构类别，
   并与 `GSB.irSignature`（200 窗口同一纯内核签名）逐条相等。
8. 资料员一次核对结果：`reports/release-scope-report.md`（及 `.json`）列出参与条数、资源范围、
   外部主机分类与被排除内部类别；结论与 `dist/` 实际扫描一致，泄漏时强制不通过。

## 七、主要验证产物

- `reports/verification-report.json` / `verification-report.md`：总编排汇总（阶段、21 闸门、证据快照）。
- `reports/corpus-metrics.json`：Node 同核语料指标。
- `reports/browser-security-metrics.json`：真实 Chromium 全量 584 条安全/网络/保真/延迟报告。
- `reports/browser-performance.json`：200 窗口基准与 UI/实测 P95 明细。
- `reports/browser-release-check.json`：公开产物资源、图标与 dist 内签名浏览器侧旁证。
- `reports/release-scope-report.json` / `.md`：发布范围核对（资料员交付件）。
- `reports/playwright-results.json`：Playwright JSON 报告（5 expected / 0 unexpected）。
- `reports/verification-run.log`：最终一次 `npm run verify` 的完整控制台日志（exit 0）。
- `artifacts/popup-legal.png` / `artifacts/popup-adversarial.png`：真实 Chromium 弹窗视觉样例（2x DPR）。
