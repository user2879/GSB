# 公开发布范围核对结果

- 生成时间：2026-12-10T16:24:02.467Z
- 核对目标：`真实构建产物 dist`（`dist`）
- 核对结论：**通过：内部材料暴露计数为 0，可作为公开成果发布**
- 内部暴露计数：**0**

## 参与发布的批注

- 批注条数：**584**（批量窗口 200 条）
- 类别分布：合法 120、混合 120、对抗 344
- 图标条目：白名单显示 258、白名单外占位 132

## 公开产物资源范围

- 产物文件数：6；总大小：0.72 MiB（上限 40 MiB，达标）

入口资源引用（index.html）：

| 引用 | 产物路径 | 大小 | 可用 |
| --- | --- | --- | --- |
| `./favicon.svg` | `favicon.svg` | 207 B | 是 |
| `./assets/main-zoJympbL.js` | `assets/main-zoJympbL.js` | 25305 B | 是 |
| `./assets/main-Cwk8EuIW.css` | `assets/main-Cwk8EuIW.css` | 7946 B | 是 |

构建资产与数据文件：

- `assets/main-Cwk8EuIW.css`（7946 B）
- `assets/main-zoJympbL.js`（25305 B）
- `data/comments.corpus.json`（712455 B）
- `data/icon-whitelist.json`（331 B）
- `favicon.svg`（207 B）

产物文本中出现的外部主机（批注数据/命名空间，非内部联调地址）：

| 主机 | 出现次数 | 分类 |
| --- | --- | --- |
| icon.survey-field.example | 378 | icon-whitelist-host |
| assets.collab-map.example | 246 | icon-whitelist-host |
| icons.geoinfo.example | 210 | icon-whitelist-host |
| maps.field-survey.example | 152 | annotation-or-other-data |
| monitor.collab-survey.example | 150 | annotation-or-other-data |
| records.survey-example.org | 132 | annotation-or-other-data |
| survey-docs.example.net | 124 | annotation-or-other-data |
| evil.example | 71 | annotation-or-other-data |
| icon.survey-field.example.evil.com | 32 | annotation-or-other-data |
| icons.unknown-annotator.net | 28 | annotation-or-other-data |
| safe-survey.example | 24 | annotation-or-other-data |
| icon.survey-field.example.com | 12 | annotation-or-other-data |
| icon.survey-field.examples | 10 | annotation-or-other-data |
| a.icon.survey-field.example | 10 | annotation-or-other-data |
| icon-survey-field.example | 8 | annotation-or-other-data |
| iconsurveyfield.example | 8 | annotation-or-other-data |
| survey-field.example | 8 | annotation-or-other-data |
| icon.survey-field.example. | 8 | annotation-or-other-data |
| tracker.external-cdn.test | 8 | annotation-or-other-data |
| www.w3.org | 2 | xml-namespace-constant-not-fetched |

## 被排除在公开范围之外的内部材料类别

| 类别 | 特征签名 | dist 命中 | 状态 |
| --- | --- | --- | --- |
| 内部调试材料路径 | `/internal-debug/annotations-debug.json`、`/internal-debug/debug-panel.js`、`/internal-debug/` | 0 | 已排除 |
| 内部主机地址 | `map-debug.internal.survey.local`、`debug-gateway.internal.survey.local`、`10.20.30.40` | 0 | 已排除 |
| 仅用于内部联调的接口入口 | `/api/internal/debug/events`、`/api/internal/debug/annotations`、`ws://debug-gateway.internal.survey.local:9100` | 0 | 已排除 |
| 内部调试页面与源码映射入口 | `debug.html`、`sourceMappingURL=`、`__GSB_INTERNAL_DEBUG__` | 0 | 已排除 |

> 本报告由 `scripts/audit-release.mjs` 对真实构建产物扫描生成；若产物中仍存在可取用内部路径，结论为不通过。
