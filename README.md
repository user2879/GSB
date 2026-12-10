# 石窟壁画病害注记登记台

面向石窟壁画修复组资料员与协作院校的本地前端工程，包含三个可独立访问的页面：

- `/`：注记编辑与提交页。可从 240 条授权语料中选择病害，编辑描述、影像来源和侧边复核签名，提交前核对实际控件快照与目标地址。
- `/registry/`：来源登记入口回执页。显示本机登记端已接收的注记与幂等结果。
- `/published/`：只读公开成果页。仅加载公开注记所需语料与渲染代码，不引用任何登记入口。

## 快速运行

```bash
npm install
npx playwright install chromium   # 首次执行浏览器验收时使用
npm run build
npm run serve                     # http://127.0.0.1:4173/
```

`npm run serve` 同时提供同源来源登记接口 `POST /api/registry`。若 4173 端口被占用：

```bash
PORT=4199 npm run serve
```

开发模式与静态预览：

```bash
npm run dev       # Vite 开发服务，含本地登记接口与路由别名
npm run preview   # 预览已构建的 dist/
```

## 本地资料

- `data/annotations.corpus.json`：240 条授权注记，223 条公开；覆盖空描述、仅一个来源、同名重复来源、嵌套字段结构、跨表单 `form` 归属，以及相对路径、异常协议、异常绝对写法、清单外主机四类来源边界。
- `data/host-allowlist.json`：登记入口与影像来源的主机/协议清单。当前登记入口为同源 `/api/registry`，影像来源只接受 `https://assets.mural-archive.example`。
- `scripts/generate-corpus.mjs`：确定性重建上述语料；`npm run gen:corpus`。
- `scripts/prepare-data.mjs`：校验资料规模与边界覆盖，生成前端构建所用 JSON。`npm run build` 会自动执行。

`src/generated/`、`dist/`、`reports/*.png` 为生成物，不应手工编辑。

## 提交语义

提交动作只使用浏览器原生 `FormData(annotationForm)` 的结果，不通过界面状态另拼字段，也不使用 `querySelectorAll` 猜测控件集合。因此：

- 注记表单内、且未被其他 `form` 属性改归属的控件会提交。
- 放置在侧边栏但带 `form="annotation-form"` 的复核签名会提交。
- 物理位于注记表单内、但 `form` 指向辅助表单的控件不会误入载荷。
- 同名 `sourceUrl` / `sourceLabel` 控件按原始顺序全部保留，空描述字段也会保留。
- 目标地址从表单当前 `action` 解析，并在预览区显示；提交时复用同一地址。地址主机不在策略内时不发请求。

实际请求体采用 `application/x-www-form-urlencoded`，与表单默认编码一致，避免 multipart 换行规范化影响逐字一致性。每条请求携带稳定幂等键 `mural-annotation:<注记编号>`。

## 队列与失败重试

- 全局最多 8 条在途请求；其余注记显示为“待提交”，不会提前显示“已登记”。
- 单条失败显示“未登记 · 回执失败”，并保留首次提交的完整字段快照。
- “按首次快照重试”不会读取失败后修改的编辑值，重试 URL 编码字节与首次一致，幂等键保持不变。
- 单个失败只影响该条，其他队列项继续提交。

## 公开产物

`scripts/postbuild.mjs` 将公开页所需的 HTML、JS、CSS、语料复制到 `dist/published/assets/`，使 `/published/` 成为可独立托管的目录。公开页：

- 不包含 `<form>`、`action`、`formaction`、`fetch` 或登记接口路径。
- 不加载编辑页或来源登记页代码。
- 按原始段落、引用块和来源条目顺序渲染；空文本注记仍保留卡片，唯一来源仍保留一个列表项。

`npm run build` 末尾自动运行 `scripts/audit-public.mjs`，从 `/published/` 和 `/published.html` 的实际依赖图审计提交动作、登记入口、source map、`/src/` 与构建机绝对路径。报告写入 `reports/public-artifact-audit.json`。

## 验证

```bash
npm test                    # 主机策略、表单归属、载荷保存、公开渲染、限并发队列
npm run build               # 类型检查、生产构建、公开产物审计
node scripts/verify-browser.mjs   # Chromium 双视口端到端验收
```

浏览器验收脚本会自行启动临时静态服务，并生成：

- `reports/browser-verification.json`
- `reports/corpus-summary.json`
- `reports/public-artifact-audit.json`
- `reports/editor-1280x800.png`、`reports/editor-480x900.png`
- `reports/public-1280x800.png`、`reports/public-480x900.png`

当前资料上的实测结果：

| 项目 | 1280×800 | 480×900 |
| --- | ---: | ---: |
| 单条提交显示 P95 | 14.9 ms | 13.0 ms |
| 载荷字段不符 | 0 | 0 |
| 非白名单请求 | 0 | 0 |
| 编辑区到来源列表偏移 | 487.77 px | 487.77 px |
| 累计布局位移（CLS） | 0 | 0 |
| 公开注记卡片 | 223 | 223 |
| 公开页字面一致率 / 结构保留率 | 100% / 100% | 100% / 100% |

连续提交实测：223 条有效注记全部到达登记入口，17 条非法来源均在本地拒绝；在途峰值 8，待提交积压可见，保留资料总量约 0.16 MiB。失败重试的请求体逐字节一致，同一注记在登记端仅一条记录。
