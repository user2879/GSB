# 触觉地图设计工作台

单页 React + TypeScript（Vite 构建）应用，供无障碍地图设计小组在同一页面完成触觉符号拖动、压纹图层切换与最终稿核对。所有资料本地维护，构建产物由只读 Node.js 静态服务托管，不依赖外部账号或线上资源。

## 快速开始

```bash
npm install
npm run gen          # 生成 standard(60 区域/600 条目) 与 large(120/1200) 确定性资料及人工最终稿
npm run build        # 类型检查 + 生产构建到 dist/
npm run preview      # 只读静态服务 http://localhost:4173
npm test             # Playwright 双视口验收（共 48 个用例（双视口各 24））
```

无头 Chromium 缺少系统库时，通过 `BROWSER_LIBS_PATH` 指向预置库目录，`playwright.config.ts` 会将其加入 `LD_LIBRARY_PATH`：

```bash
BROWSER_LIBS_PATH=/path/to/.playwright-libs/root/usr/lib/x86_64-linux-gnu npm test
```

辅助脚本：`node scripts/bundle-report.mjs`（真实 gzip 体积）、`node scripts/measure.mjs`（可编辑时刻、切换 P95、长任务、CLS）。

## 资料与目录

- `public/data/<dataset>/map.json`：区域轮廓（含单符号区域、重复顶点、自交轮廓、单区域图层）、符号定义、摆放条目。
- `public/data/<dataset>/final.json`：人工确认最终稿（每条目的最终坐标、压纹图层、序号）与编辑脚本；由 `scripts/generate.ts` 调用与应用同一份 `src/core/reducer.ts` 确定性产出，保证基准与实现同源。
- `public/data/<dataset>/patterns/*.svg`：本地符号图样；`patternFile: null` 表示资料中确实没有图样。`broken` 数据集含一个损坏图样用于错误态验证。

## 针对实际故障的设计

- 前几次拖动丢失 / 一下拖动记两笔 / 偏半格：`src/core/bus.ts` 在框架之外捕获指针手势，每个手势仅在 `pointerup` 合成一笔带唯一 `gestureId` 的命令；`src/core/reducer.ts` 以 gestureId 幂等去重，坐标统一经 `src/core/geometry.ts` 吸附到网格并夹取到画布范围。
- 未可编辑时的输入：`index.html` 内联脚本先于应用建立 `window.__preboot` 队列；可编辑前的拖动/改层入队，`ready()` 时按 FIFO 一次性并入，严格计数、不丢不重。
- 切层后长时间空白：所有图层的 SVG 组始终挂载，切换仅翻转 `visibility`，不重新挂载/取回；可编辑前的切层意图在启动时恢复，无空白期。
- 窄屏错位与跳动：所有区域固定尺寸并预留空间，字体本地化（`public/fonts`），累计布局位移为 0；480px 断点下面板转为横向条，符号条目数与图层控件保持不变。

## 业务要求与验证映射

| 要求 | 实现要点 | 测试 |
| --- | --- | --- |
| 1 最终稿逐条一致 | 纯函数 reducer，坐标/图层/序号单一数据源 | `tests/e2e/consistency.spec.ts` |
| 2 三时机拖动与计数 | preboot 队列 + 手势状态机 + 幂等命令 | `consistency.spec.ts`（含真实指针与快速批） |
| 3 体积/可编辑时刻 | gzip JS+CSS 约 51 KiB（<180），可编辑约 0.3–0.45s（<1.6s） | `performance.spec.ts`、`bundle-report.mjs` |
| 4 切换时延/长任务 | 纯 visibility 切换，P95 约 50–65ms，切换期长任务 0 | `performance.spec.ts`、`measure.mjs` |
| 5 布局/位移/可见性 | 固定栅格 + 响应式不断点隐藏，CLS=0 | `layout.spec.ts` |
| 6 零偏移/图层标识一致 | 切层不改状态；指示器与可见组同源 | `drift.spec.ts` |
| 7 图样状态可区分 | 等待中转圈、无图样显示区域/符号编号、错误态三态分离 | `patterns.spec.ts` |
| 8 编辑记录一一对应 | 每笔命令一条可读历史，手势 ID 唯一，长列表 `content-visibility` | `history.spec.ts` |

度量产物：`artifacts/bundle-report.json`、`artifacts/runtime-metrics.json`、`artifacts/playwright-report.json`。
