# 区域供热触觉地图 · 预览工作台

面向无障碍制图的单入口 TypeScript 工作台：按图幅取得触觉符号、区域轮廓与盲文注记，在 1440×900 与 480×900 视口核对点、线、面描摹，并由同一份运行时记录生成可交制版的浮雕母版 JSON。

生产产物位于 `dist/`，由一个只读 Node.js 静态服务托管；运行时无第三方网络依赖，中文字体为本地字符子集（35 KiB）。

## 运行

```bash
npm install
npm run build      # 生成 70/240 两档资料、类型检查、生产构建
npm run preview    # 只读静态服务，默认 http://127.0.0.1:4173
npm test           # 构建后在 2 Mbps / 120 ms 下执行双视口验收
```

可选参数：`node scripts/serve.mjs --host 0.0.0.0 --port 4174`。服务只接受 `GET/HEAD`，不支持写入；`/data/` 缺文件会明确返回 404，页面路由回退到单一入口 `index.html`。

## 资料与资源边界

- `/data/manifest-70.json`、`/data/manifest-240.json`：图幅目录，只在用户展开索引或进入编排工作台后取回。首屏不下载目录。
- `/data/sheets/Hxxx/index.json`：单图幅轮廓、12 条符号引用与盲文注记。
- `/data/sheets/Hxxx/symbols/Sxx.json`：该图幅归档的 0–5 份符号定义副本。
- `/data/symbols/Sxx.json`：共享符号库的紧凑描摹定义。运行时只对当前图幅 `placements` 中实际出现的 `symbolRef` 发起请求，并按符号 ID 在内存中复用；本图幅符号集内未被引用的定义不会下载。

首屏请求序列只有：入口脚本/样式、本地字体、当前图幅 `index.json`、当前排布实际引用到的符号定义。他图幅目录、轮廓、排布和符号定义均为 0 字节；首屏完成后才允许用户主动展开目录或切换图幅。

## 预览与编排

- 点符号绘制点位、触觉点阵与外接框；线符号绘制起终点、走向箭头与连续凸线；面符号绘制填充纹理与边界。
- 盲文注记以 SVG 文本逐字原样渲染，`data-region-id` 与 `data-braille-text` 保留区域归属和原文，侧栏可直接回查。
- `编排工作台` 可选择当前符号、以点/线/面工具在地图上描摹并写入盲文；修改只影响本次母版，不写回本地资料。
- `预览确认` 固化当前核对结果，`输出浮雕母版` 生成与预览同源的 `*-relief-master.json`，并暴露为 `window.__tactileMaster`。

## 显式异常图幅

三档异常在桌面和窄屏上都使用不同状态色、状态文案与图形占位，不会呈现为可与相邻图幅混同的空白：

| 图幅 | 状态 | 呈现 |
| --- | --- | --- |
| `H012` | `empty-braille` | 盲文注记为空提示，轮廓与 12 个符号仍完整呈现 |
| `H024` | `single-point` | 唯一轮廓点以十字与圆环标出 |
| `H036` | `missing-symbol` | 引用 `S99` 原位显示缺符号叉线，状态区明确报出缺失引用 |

## 描摹回查

侧栏“描摹回查”按图幅编号与符号引用（`S01`）或描摹条目（`H001-P03`）查询当前已呈现结果。返回项中的 `points` 与 `bbox` 直接来自本次渲染记录，并与 SVG 节点上的 `data-points`、`data-bbox` 一致。

同一能力也暴露给自动化核对：

```js
window.__tactileMap.queryTrace('H001', 'S01');
// { sheetId, symbolRef, count, bbox, matches: [{ placementId, kind, points, bbox, ... }] }

await window.__tactileMap.switchSheet('H014');
window.__tactileMap.getMetrics();
window.__tactileMap.initialResources; // 首屏实际完成响应与字节归属
```

别名：`window.__tactile`、`query`、`lookupTrace`、`getTrace`、`getTraceData`、`getTraceMatches`。

## 验收指标

`npm test` 在 Chromium 中通过 CDP 将网络固定为下行 2 Mbps、RTT 120 ms，并分别以 1440×900、480×900 视口运行。最近一次结果写入 `artifacts/runtime-metrics.json` 与 `artifacts/result.json`。

- 首屏脚本/样式/引用符号约 20.2 KiB；240 图幅相对 70 图幅首屏传输增幅为 0%。
- 首屏导航至可交互约 0.72–0.85 s，已描摹 12 个符号；他图幅与未引用符号字节均为 0。
- 切换 13 个图幅的 P95 约 150–180 ms（桌面与 480 px），切换期最长主线程任务 0 ms。
- 回查错配 0 条；三种异常状态计数和呈现在两视口一致。
- 常规图幅轮廓固定外接框跨图幅偏移 0 px；480×900 下轮廓与盲文同时可见。
- 可交互后 CLS 远低于 0.08/0.12；常驻 JS 内存约 3 MiB。

## 目录

```text
src/main.ts                 首屏装载、SVG 描摹、切换状态机、回查与母版
src/styles.css              固定栅格、响应式布局、状态与触觉样式
scripts/generate-data.mjs   70/240 档确定性资料与本地字符集素材
scripts/serve.mjs           只读静态服务、gzip 与按 mtime 失效的缓存
scripts/bundle-report.mjs   生产资源体积报告
tests/verify.mjs            受限网络双视口验收与指标产物
```
