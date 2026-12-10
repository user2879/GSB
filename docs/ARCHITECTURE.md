# 剧场灯光 Cue 预览台 — 设计与验收说明

## 技术选型
- Vite + TypeScript，**零运行时框架**：首屏 JS+CSS 约 32 KiB（gzip 约 10.6 KiB），落在
  「首屏 ≤240 KiB」档位，给受限网络（1.6 Mbps / RTT 150 ms）留足预算。
- 预览舞台用单个 SVG、固定 `viewBox=0 0 1000 720` + `preserveAspectRatio=meet`：
  灯位、色温标识、cue 名称全部位于同一矢量坐标系，随容器等比缩放，不产生 DOM reflow，
  从根上保证跨视口的相对位置稳定与低 CLS。
- 状态用细粒度 store（`cueId#positionId` 复合键），渲染只更新发生变化的单个灯位节点，
  避免「数十次操作无反应、松手整块重排」。

## 目录结构
- `src/data/` 类型定义与确定性场景生成器（含空灯位 `id%8==7`、单灯 cue C001、同灯位跨多 cue）。
- `src/state/store.ts` 唯一数据源；空灯位 `canDrop()` 恒为 false，杜绝相邻拖放填入。
- `src/render/preview.ts` SVG 舞台渲染器，三态可视化：空灯位（虚线橙圈+「空位」）、
  未布灯（灰圈）、已布灯（色温填充+灯具图标+光束角锥+色温标签）、进行中（蓝色虚线脉冲环+「放置中」）。
- `src/render/color.ts` 色温 K→RGB（Tanner Helland 近似）与对比色文字。
- `src/interaction/drag.ts` Pointer Events 拖放，落地与调色均做 P95 埋点。
- `src/interaction/dock.ts` 窄屏（≤900px）拖放坞：拖动时底部出现同坐标系迷你舞台，
  解决单列布局下预览区与灯具库无法同屏的问题，落点与主预览实时同步。
- `src/perf/metrics.ts` P95、长任务（PerformanceObserver longtask）、CLS、TTI 埋点，
  通过 `window.__lightingMetrics` 暴露给验收脚本。

## 关键正确性保证（对应业务要求 1/5/6/8）
- 空灯位：数据层拒绝 drop，渲染层恒为 `data-state="empty"`，与进行中态视觉互斥。
- 单灯 cue：C001 仅 1 条 entry，切换后该灯正常 `active` 呈现。
- 同灯位跨 cue：按 `cueId#positionId` 分别存储，切换 cue 全量重渲染当前 cue，
  不读取其他 cue 的灯具/色温，杜绝串用与残留。
- 检索：`search({cueId, positionId})` 与渲染共用同一 store，结果天然一致。

## 性能策略（对应要求 2/3/4/7）
- 首屏节点构建按每 60 个灯位分块、块间 `setTimeout(0)` 让出主线程，任何单任务 < 150ms。
- TTI 在全部节点渲染完成后的 rAF 打点，此时 40 盏灯已可见（要求 ≥12/20）。
- 拖放/调色只做单节点属性更新，实测 P95 约 15ms / 0.5ms，远低于 160/120ms 上限。
- 无框架、无 webfont、图标为内联 SVG symbol，首屏请求数与体积最小化。

## 运行方式
```bash
npm install
npm run build          # 类型检查 + 生产构建
node scripts/serve.mjs # 托管 dist/，默认 http://127.0.0.1:8413
npm run test:e2e       # Playwright over CDP 驱动 Chrome（见下）
```
场景规模可通过查询参数指定：`?scale=灯位数-cue数-灯具数`，
如 `?scale=60-20-30` 或默认 `240-60-80`。

## E2E 验收
`tests/e2e/run.mjs` 自动拉起 Chrome 的远程调试端口并经 CDP 连接，覆盖：
两视口逐条对应、空灯位保护、单灯 cue、跨 cue 不串用、拖放/调色 P95、长任务、
进行中提示、检索一致性、视口变化位置偏差、CLS、切换无残留、持续操作 P95 上浮、
两档网络 TTI 与可见灯具数。当前结果 **39/39 通过**。

WSL 无 Linux Chromium 时使用 Windows Chrome：
`chrome.exe --headless=new --remote-debugging-port=9222`，脚本经
`chromium.connectOverCDP('http://127.0.0.1:9222')` 连接。
