# 巡堤离线检索台

无网络堤段条件下，对防洪闸站历史水位与闸门开度监测记录进行组合查询的纯前端离线应用。
监测记录与查询清单均为本地静态资源，首次访问后由 Service Worker + IndexedDB 完整缓存，
断网后刷新与查询照常工作。

## 技术选型与查询方式

- 纯 TypeScript + Vite，无运行时框架依赖，首屏 JS+CSS 约 19 KiB。
- 监测记录采用自定义紧凑二进制格式（`.dfkd`），零解析开销、可随机访问，避免 JSON 解析的长任务与内存尖峰。
- 数据装载、索引与查询全部在 Web Worker 内完成，主线程只负责渲染，输入框在查询期间始终可键入。
- 双索引 + 二分定位：
  - 站点索引 `(stationId, time, seq)`：命中“按站名 + 时间窗”的主路径，先二分夹出站点段与时间段，再线性过滤桩号。
  - 时间索引 `(time, seq, stationId)`：覆盖无站点筛选的纯时间窗、纯桩号与无条件查询。
- 索引天然有序，同一站点同一秒的重复上报按 `seq`（该秒内上报先后）稳定归属，重复记录一条不丢、不合并。
- IndexedDB 按“数据集 + 字节长度 + 记录数”版本化缓存解析后的 ArrayBuffer，数据更新自动失效；
  Worker 仅保留最近 4 次查询的命中缓冲，控制长班次下的常驻内存。

## 数据与查询语义

- 桩号区间为闭区间，端点记录必须命中；时间窗为闭区间，起止秒均包含。
- 站名按原文字面匹配（含多字节字符与空格），不做模糊匹配。
- 闸门开度缺失以 Float32 NaN 存储，命中后在页面明确标注“缺失（未上报开度）”。
- 覆盖范围内无记录返回明确无命中结论；时间窗超出索引覆盖范围时提示“尚未同步”，与“确实无记录”区分。
- 每条记录 28 字节：`u32 id | u32 stationId | u32 time(秒) | u32 seq | f32 stake | f32 water | f32 gate`。
- 数据集：`public/data/200k`（199,919 条）与 `public/data/600k`（599,181 条），各含
  `records.dfkd`、`meta.json`、`queries.json`（14 条边界查询清单）、`expected.bin`（期望命中序列）。

## 目录结构

- `src/core/format.ts`：二进制数据文件读取与字段访问。
- `src/core/query.ts`：组合查询引擎（二分边界 + 区间扫描）。
- `src/core/idb.ts`：IndexedDB 版本化缓存。
- `src/core/protocol.ts`：主线程与 Worker 的消息协议（用显式 has* 标志传递可空条件）。
- `src/worker/search.worker.ts`：数据装载、缓存、查询、分页。
- `src/main.ts`：UI 控制器、三种可区分状态、分页、性能指标与 SW 注册。
- `public/sw.js`：离线 Service Worker（运行时缓存，去查询串键）。
- `scripts/generate-data.mjs`：生成两组数据、查询清单与期望命中。
- `scripts/verify-node.mjs`：独立 Node 校验器，用独立实现逐条核对命中集合与顺序。
- `scripts/perf-test.mjs`：Playwright 浏览器端全量验收（两种视口 × 两种规模 + 离线）。
- `scripts/serve.mjs`：生产构建产物的本地静态服务器。

## 运行与构建

```bash
npm install
npm run gen:data     # 生成 public/data 下的 200k / 600k 数据与查询清单
npm run build        # 类型检查 + Vite 生产构建，产物在 dist/
npm run preview      # 静态托管 dist/（默认端口见脚本，可用 PORT 环境变量调整）
```

浏览器打开 `index.html?d=200k` 或 `index.html?d=600k` 切换数据集。

## 验收方式

```bash
npm run verify:node  # Node 侧 28 条查询命中与顺序零错配
npm run perf         # Playwright 全量验收，报告写入 artifacts/perf-report.json
```

`perf-test.mjs` 会自行启停静态服务器，覆盖：

- 1366×768 与 390×844 两种视口、200k 与 600k 两种规模。
- 14 条边界查询（桩号端点、同秒重复、缺开度、空命中、多字节空格站名、跨站、无条件等）的命中集合与前 50 条顺序。
- 查询 P95、PerformanceObserver 长任务、导航可交互时刻、首屏 JS+CSS 体积、稳态 JS 堆内存、规模增幅。
- 加载中 / 无命中 / 缺开度三种可区分状态，以及断网刷新后的离线查询。

### 实测结果（headless Chromium，本机）

- 首屏 JS+CSS：约 18.9 KiB（限额 210 KiB）；可交互时刻 0.35–0.76 s（限额 2.4 s）。
- 组合查询 P95：13–24 ms（限额 180 ms）；最长任务 0 个超过 50 ms（限额 300 ms）。
- 稳态常驻 JS 堆：约 9.5 MiB（限额 320 MiB）。
- 600k 相对 200k 的 P95 增幅：33%–48%（限额 130%）。
- 断网刷新后索引正常装载，离线组合查询返回正确命中。

> 运行 Playwright 若提示缺少 `libnspr4`/`libnss3`/`libasound2` 等系统库且无 sudo，
> 可用 `apt-get download` 取 deb 后解压到用户目录，并在启动 Chromium 时经
> `LD_LIBRARY_PATH` 注入（`scripts/perf-test.mjs` 已内置该注入逻辑，路径为
> `~/chrome-libs/extracted/usr/lib/x86_64-linux-gnu`）。
