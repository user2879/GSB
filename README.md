# 公益志愿联盟 · 活动页面发布工程

面向志愿者与协作单位的活动页面发布工程。输入为各领队分批交来的内容片段（含带命名空间前缀的内联 SVG
徽标、带前缀的数学公式、变形字符实体、变形属性分隔、外链插画与未闭合结构），输出分为：

- **公开浏览视图**：零脚本、零调试映射、零筹备内容的纯静态站点（`dist-public/`），由本地只读静态托管承载。
- **活动编辑视图（内部）**：Vite 构建的工作台（`dist-editor/`），含活动编辑预览、内容结论视图、筹备区段内部视图。
- **内容结论数据（内部）**：`dist-internal-data/conclusions.json`，逐片段记录保留 / 拒绝 / 人工复核 / 内部不可公开结论。

## 目录结构

```
src/
  shared/            与运行环境无关的共享核心
    types.ts         数据模型
    entities.ts      变形字符实体修复与转义
    tokenizer.ts     容错分词器（注释、声明、残缺标签）
    tag-parser.ts    容错标签/属性解析（竖线分隔、缺等号、缺引号）
    parser.ts        命名空间归一化、白名单消毒、自动闭合、语义特征记录
    url-policy.ts    插画主机校验（公开清单 / 内部地址 / 清单外主机）
    illustrations.ts 允许插画的本地化改写与占位 SVG
    pipeline.ts      片段管线：替换活动名称 → 实体修复 → 解析消毒 → 结论判定
  data/generate.ts   确定性数据集生成器（260 / 440 / 620 三档规模）
  public/public.css  公开站点样式（4.7 KiB，含 MathML 分层与防位移规则）
  editor/            内部工作台（编辑视图、结论视图、筹备视图）
scripts/
  build-public.ts    公开静态站点构建（零脚本 HTML + 本地插画 + 内部结论数据）
  sync-editor-assets.ts 内部构建后同步本地插画
  serve.ts           只读静态服务器（禁目录索引、拒 .map、仅服务 dist-public）
  verify.ts          Chromium 综合验收（25 项）
  editor-smoke.ts    内部工作台冒烟测试
  run-all.ts         三档规模总验收编排
```

## 内容结论口径

| 结论 | 类别 | 公开呈现 |
| --- | --- | --- |
| 保留 | `ok-clean` / `ok-entity-repaired` / `ok-attribute-repaired` | 修复后正常呈现 |
| 拒绝 | `reject-illegal-host` / `reject-internal-address` / `reject-unsafe-markup` | 可辨识占位卡片，结论视图可按编号与活动查回拒绝类别 |
| 人工复核 | `review-unclosed-structure` / `review-unknown-namespace` / `review-ambiguous-entity` | 内容可见，顶部挂“待人工复核”横幅 |
| 内部不可公开 | `internal-prep-section` | 不进入公开页，仅在内部结论与筹备视图留痕 |

关键规则：

- 带前缀的 SVG / MathML 通过 `xmlns:prefix` 声明解析命名空间，归一化为标准 `svg` / `math` 元素；
  未闭合根元素在遇到 HTML 边界时自动闭合，避免吞掉后续正文造成静默丢失。
- 插画仅允许引用发布范围声明中的公开主机；内部地址与清单外主机一律拒绝并给占位。
- 允许的插画在构建期改写为 `dist-public/illustrations/` 下的本地副本，公开页不发出任何外部主机请求。
- 筹备区段从公开产物中整体排除，其余片段的相对顺序保持不变。

## 运行步骤

```bash
npm install
npx playwright install chromium      # 若系统库缺失，见下文“Chromium 依赖”

npm run generate                     # 生成 data/datasets/dataset-{260,440,620}.json
npm run build:internal               # 构建内部工作台 dist-editor/
DATASET_SCALE=620 npm run build:public   # 构建公开站点 dist-public/
npm run serve:public                 # 只读静态托管 http://127.0.0.1:4781/
DATASET_SCALE=620 npm run verify     # 单档规模综合验收
npx tsx scripts/run-all.ts           # 三档规模（260/440/620）总验收
```

## 验收项（scripts/verify.ts，共 25 项）

- 零暴露：无 `.map`、无目录索引、无筹备区段原文、无 `<script>`、无内联事件、无 `javascript:` URI。
- 零脚本 / 零越界请求：Chromium 实测两个视口下 script 请求为 0，清单外主机请求为 0。
- 呈现一致率：SVG 须为含图形子元素且有布局尺寸的图形；MathML 须含分层结构（分式、上下标、根号等）；
  合计一致率 ≥ 99%，且无裸标记文本节点、无静默丢弃。
- 占位与可查回：被拒片段占位数 = 拒绝结论数，编号可在结论视图按拒绝类别查回。
- 性能（Fast 4G + 4× CPU 节流）：1440×900 TTI ≤ 2.0s、首屏脚本+样式 ≤ 700 KiB；
  390×844 TTI ≤ 3.2s、首屏 ≤ 500 KiB；两视口 CLS ≤ 0.10。
- 第 5 项替代档位：1440×900 下“≤520 KiB 且 ≤2.6s”或“≤1.6s 且 ≤950 KiB”二选一。
- 第 6 项：620 片段相对 260 片段的首屏脚本+样式字节增长 ≤ 120 KiB（样式为同一 4.7 KiB 文件，增长 0 B）。
- 顺序一致：排除筹备区段后，公开页片段顺序与原始顺序完全一致。

## Chromium 依赖

无 root 环境下，Playwright 的 Chromium 可能缺少 `libnspr4` / `libnss3` / `libasound2`。
工程已将用户态解包的库存于 `.local/chromium-libs/`，验收脚本启动浏览器时自动注入 `LD_LIBRARY_PATH`，
无需 sudo。

## 隔离说明

- 公开服务器根目录固定为 `dist-public/`，对 `.map`、隐藏路径、`dist-internal-data/` 一律返回 404，目录请求返回 404。
- `dist-editor/` 与 `dist-internal-data/` 含筹备原文，仅供内部工作台使用，不随公开站点发布。
