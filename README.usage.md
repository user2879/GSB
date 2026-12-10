# 手稿影像浏览与转写台

面向多卷中东手稿的本地可托管构建产物。纯 TypeScript + Vite 实现，无运行时框架依赖；
资料接口为同仓 Node 服务，支持卷宗快照、增量修订、304 协商缓存、内容寻址影像与 SSE 修订通知。

## 目录结构

- `src/core/` 领域模型与纯逻辑：快照应用增量、邻接页选择、分片调度、API 客户端、状态机 store
- `src/ui/` DOM 组件：虚拟页清单、影像面板、转写面板、同步状态徽章
- `server/` 本地资料接口与夹具生成器（含有效 JPEG 生成器）
- `scripts/` Playwright 基准、E2E 验收、布局与首屏体积检查
- `tests/unit/` Vitest 纯逻辑单测
- `data/` 本地夹具（卷宗修订历史 + 影像）
- `dist/` 可直接托管的构建产物

## 常用命令

```bash
npm install
npm run generate          # 生成默认 12 卷夹具（含 1/8/150/300 页边界卷宗）
npm run build             # 类型检查 + 生产构建到 dist/
npm run serve             # 同机托管 dist/ 与资料接口（默认 http://localhost:5179）
npm test                  # Vitest 单元测试
npm run size              # 首屏 JS/CSS 体积与档位判定
npm run bench             # Playwright 量化基准（一致性/传输/恢复/长任务/CLS/布局）
npx tsx scripts/e2e-requirements.ts   # 第 6/7/8 条功能 E2E
```

### 满规模数据

```bash
npm run generate -- --volumes 45 --full
```

### 5 分钟后台停留验证

```bash
npx tsx scripts/bench-runner.ts --volumes vol-004 --viewports 1280x800 \
  --iterations 1 --background-ms 305000
```

### 无 root 环境的 Chromium 依赖

本机无系统级安装权限时，Playwright 浏览器所需共享库已解包到
`~/.local/chromium-libs/extracted`，运行 Playwright 脚本前导出：

```bash
export LD_LIBRARY_PATH="$HOME/.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu:\
$HOME/.local/chromium-libs/extracted/usr/lib/x86_64-linux-gnu/nss"
```

## 需求对照

| 要求 | 实现位置 | 验证方式 |
| --- | --- | --- |
| 1 恢复后零错配 | `src/core/snapshot.ts`、`src/core/store.ts` | bench 错配统计 + 单测 |
| 2 传输 ≤1.30 倍 | 增量 delta、304、内容寻址 immutable 影像 | bench 传输倍数 |
| 3 恢复 P95 ≤800ms、长任务 ≤200ms | `src/core/scheduler.ts` 分片 + 虚拟列表 | bench 计时与 longtask |
| 4 首屏体积/TTI 两档 | 无框架单包构建 | `npm run size` + bench TTI |
| 5 视口位置/CLS/窄屏增幅 | CSS Grid 固定栅格、保留尺寸 | bench + `layout-assert` |
| 6 页码保持/邻接跳转/标识一致 | `adjacentExistingPage`、头部修订与页码标识 | E2E |
| 7 核对态外观与录入锁 | `SyncState` 徽章、提交与草稿守卫 | E2E + 单测 |
| 8 删除/新增页处置、失效影像不取用 | 幽灵行、新增标记、影像 URL 随清单切换 | E2E + bench 请求审计 |
