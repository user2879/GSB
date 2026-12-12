# 验收记录

最终一次完整流水线于 2026-12-12 10:28–10:34（Asia/Shanghai）运行：

```bash
npm run verify
```

该命令依次执行 Vitest、确定性语料生成、数据归一化、TypeScript 严格检查、Vite 生产构建、公开产物审计、真实 Chromium 双视口全量验收和行稳定性验收。

## 自动化结果

- 单元/契约测试：15/15 通过，覆盖链接准入、实体/大小写/协议相对/重复声明、预览 absent/restricted/allowed 和 560 条语料真值。
- 数据准备：560/560 条策略结论与生成真值一致，`reports/data-preparation.json` 中 `passed: true`。
- 发布审计：`reports/public-artifact-audit.json` 中 `passed: true`。
- 浏览器验收：`reports/browser-verification.json` 中 `passed: true`。
- 行稳定性验收：`reports/row-stability.json` 中 `passed: true`，14/14 场景通过。

## 题面要求对照

| 要求 | 实测证据 | 结果 |
| --- | --- | --- |
| 300–700 条、每条 0.5–16 KiB | 560 条；源 JSONL 单行 1,260–4,679 字节；`tests/corpus-contract.test.ts` | 通过 |
| 双入口与管理员查询 | `/` 公开页、`/admin.html` 核对台；管理员抽查 10 个边界编号，两视口均一致 | 通过 |
| 顶层地址不变、弹窗为 0 | 每轮 560 次展开后 `page.url()` 均等于本地站点根地址；`popup` 事件 0 | 通过 |
| 脚本/表单/父页写入为 0 | 1120 次展开的面板 DOM 无 `script/form/iframe/object/embed/on*`；探针计数与攻击 canary 均为 0；无页面错误和 CSP 违规 | 通过 |
| 展开时当前题记行不被挤出可见区 | `scripts/verify-row-stability.mjs` 覆盖两视口各 6 个抽样编号和第 28 页 `TJ-0541`；开关与卡片头部 `deltaY` 均为 0，展开后开关底边不超过视口高度，弹窗 0 | 通过 |
| 正文、窟龛、来源零错配 | 两视口各遍历 560 张卡片，逐字段比较 DOM 与数据集；`mismatchCount: 0` | 通过 |
| 三类边界覆盖 | 空正文 18、无来源 30、共享链接记录 90（54+36 条复用同一链接） | 通过 |
| 合法链接可用 | 386 条 `valid` 均渲染为 `a[href]`；40 个公开 SVG 在两视口各经 HTTP 检查为 200 | 通过 |
| 无预览 vs 受限可区分 | 70 条 `absent`、56 条 `restricted`、434 条 `allowed`；管理员结论与公开面板 testid 一致 | 通过 |
| 调试映射/源内容/内部标记为 0 | `.map` 0、`sourceMappingURL/sourcesContent` 0、禁止标记命中 0、内部路径命中 0 | 通过 |
| 公开原件可取且哈希一致 | 40/40 文件存在，SHA-256 与范围声明一致；浏览器 HTTP 40/40 返回 200 | 通过 |
| 1440×900 首屏 | 可交互 713.8 ms；审计 JS+CSS 实体 171.32 KiB（浏览器传输观测 172.49 KiB）；CLS 0.00121 | 通过第一档 |
| 390×844 首屏 | 可交互 611.3 ms；同一 JS+CSS 实体 171.32 KiB（浏览器传输观测 172.49 KiB）；CLS 0.02244 | 通过第一档 |
| 预览展开 P95 | 桌面浏览器内 10.7 ms；移动浏览器内 10.0 ms；驱动点击到可见 P95 分别 113.82 ms、118.20 ms | 通过 ≤200 ms 档 |
| 未登记/变形链接不可导航 | 144 条 invalid 均无 `href`；测试覆盖未登记主机、协议相对、大小写、字符实体和重复声明 | 通过 |
| 登记合法链接误拒 | 386 条合法链接全部接受且 href 与资料完全一致；单元测试含 50 次共享链接复用 | 误拒 0% |

## 浏览器指标口径

- `interactiveMs`：导航开始后，等待首张 `[data-testid=inscription-card]` 与搜索框可见，再读取 `performance.now()`。
- `clsFinalExcludingRecentInput`：注入 `PerformanceObserver({ type: 'layout-shift', buffered: true })`，累计非用户近期输入的布局位移。
- `browserVisibleLatency`：在捕获阶段监听真实预览按钮点击，以 `performance.now()` 为起点，在 `requestAnimationFrame` 中等待对应面板具有非零尺寸、可见性和透明度。
- `expansionLatency`：Playwright 驱动执行 `click()` 到 `waitForSelector(..., { state: 'visible' })` 的端到端驱动耗时，仅作保守参考。
- 字节数：`scripts/audit-release.mjs` 直接统计 `dist/index.html` 初始引用的本地 JS/CSS 实体字节，合计 175,428 字节（171.32 KiB）；浏览器 Resource Timing 仅统计路径以 `.js/.css` 结尾或 `initiatorType=script` 的条目，`transferSize` 合计 176,628 字节（172.49 KiB），差额来自同站响应头/传输记账，不是额外首屏资源。
- 行稳定性：`scripts/verify-row-stability.mjs` 对展开前后的预览开关和 `.card-top` 调用 `boundingBox()`，以 `y + height` 计算底边；14 个场景的纵向位移均为 0，且开关底边位于视口内。

## 复现提示

浏览器脚本按以下顺序寻找 Chromium：`CHROME_PATH`、本机 Playwright Chromium 1255、邻接环境便携 Chrome、系统 Chromium/Chrome。若 Chromium 缺少 `libnss3.so`、`libnspr4.so` 等库，脚本会尝试把已知的 Chromium 运行库目录加入 `LD_LIBRARY_PATH`。

截图保存在：

- `reports/browser-public-desktop-1440x900.png`
- `reports/browser-public-mobile-390x844.png`
- `reports/browser-admin-desktop-1440x900.png`
- `reports/browser-admin-mobile-390x844.png`

完整逐条数据、延迟分布、安全探针和全局请求记录在 `reports/browser-verification.json`。
