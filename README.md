# 野外物种图鉴

面向无网络野外样地的本地静态图鉴页。调查员可按叶形、花序、叶序、花色、果实与托叶等结构化识别键筛选候选物种，打开本地图片和离线说明核对，并依据编号与识别键在纸质清单上登记。

## 直接运行

```bash
npm install
npm run build
npm run serve
```

打开 `http://127.0.0.1:4173/`。生产构建位于 `dist/`，由 `scripts/serve.mjs` 提供本地静态服务；页面注册 `sw.js`，首次在线打开完成后即可断网重载。

常用命令：

```bash
npm run gen:catalog   # 生成本地图鉴资料，已有资料时跳过
npm run validate      # 校验资料规模、键值、图片版本与体积
npm run test:e2e      # 构建并执行真实 Chromium 端到端验收
```

如需重建资料和图片，执行 `FORCE_GENERATE=1 npm run gen:catalog`。

## 资料与实现

- `catalog/species.json`：648 个物种，包含编号、中文名、6 个识别键取值、离线说明与图片版本。
- `catalog/cache-manifest.json`：168 份共享本地图片的路径、版本、媒体类型、字节数与引用物种；另有 1 条资料索引，共 169 条资源声明。
- `catalog/images/`：168 张 80 KiB–1.2 MiB 的 JPEG/WebP 本地图片；45 个物种明确无图。
- `src/app.ts`：固定行高虚拟列表、原子筛选提交、固定层查看器、卡片三态与页面自检 API。
- `scripts/finalize-build.mjs`：构建后写入 173 项 Service Worker 预缓存声明（页面、资料、清单、全部图片、脚本和样式）。

页面通过 `window.__atlas` 暴露资料、清单、筛选结果、离线就绪 Promise、指标与查看器 API，供现场自检和自动化验收使用。查看器关闭时会清除大图引用并换成透明图，以释放解码内存；图片加载失败时只显示明确的不可用状态，不会用其他物种图片顶替。

## 验收结果

`npm run test:e2e` 当前 75/75 通过，报告写入 `artifacts/acceptance-report.json`：

- 648/648 条编号、中文名、识别键取值与图片版本零错配；45 条无图物种均显示“资料无图”。
- 首屏可交互约 164 ms（≤300 KiB 档），首屏呈现 32 条（窄屏 20 条）；脚本与样式合计约 27.3 KiB。
- 宽屏筛选 P95 约 53 ms，窄屏约 45 ms；最长主线程任务 0 ms。
- 查看器打开 P95 约 125 ms、关闭 P95 约 91 ms；列表条目位移 0 px。
- 离线重载、缓存完整性、故障图片隔离、窄屏位置审计全部通过。
- 渲染进程稳态 RSS 约 246 MiB，查看器关闭后的 JS 堆回收率 100%。
