# 变压器说明站暴露审计与发布收敛

这是一个面向静态设备说明站的发布维护工具。它把只读托管产物按字节区段扫描、按实际资源归并，生成可回查的暴露清单，并输出只含公开范围原件的净化托管树与按负责人分组的修整任务。

工具重点解决原清单的四类不可信问题：

- 整文件读取与任意分段读取的暴露记录不一致；
- 分段边界落在标记或路径中间时漏判/重判；
- 内部预览地址被归到相邻资源，而不是实际引用它的文件；
- 清理私有资源时误删声明中的公开原件；
- 全量保留扫描记录造成内存持续增长。

## 快速验证

```bash
npm install
npm test          # 声明解析、边界分段、归属、净化、查询等 6 组测试
npm run verify    # 自动生成 12 MiB / 48 MiB 样例并跑完整验收
```

`npm run verify` 会：

1. 生成 120 个说明页、被引用 CSS/JS、源映射、构建清单、公开原件和内部预览资源；
2. 每档精确生成 12 MiB 或 48 MiB 的只读托管目录；
3. 分别以整文件、131071/65537、4093 字节区段扫描并比较合并记录；
4. 以 262144 字节区段执行审计、净化和最终可达性复扫；
5. 验证新增内部配置引用的资源归属和字节范围；
6. 写入 `artifacts/verification-summary.json`。

当前样例验收结果：

| 总量 | 合并差异 | 最终暴露 | 吞吐 | 峰值 RSS | 中间区段记录峰值 | 发布判定 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| 12 MiB | 0 | 0 | 20.7 MiB/s | 82 MiB | 65 | 允许 |
| 48 MiB | 0 | 0 | 53.7 MiB/s | 117 MiB | 65 | 允许 |

性能数值会随机器波动；发布门槛由每次审计内的 `performance.json` 重新计算。

## 审计真实产物

```bash
npm run build

node dist/cli.js audit \
  --host /path/to/read-only/static-host \
  --declaration /path/to/public-scope.txt \
  --owners /path/to/owners.json \
  --out artifacts/audit-release \
  --public-out artifacts/public-release \
  --chunk-size 262144 \
  --overlap-bytes 32768
```

`--public-out` 必须是输入托管树和声明文件之外的路径。工具会：

- 对公开声明资源保留原路径；若含暴露，则等长覆写敏感字节后发布；
- 删除内部声明资源和全部 `.map` 文件；
- 不发布声明外资源，并为其暴露记录标记 `review-required`；
- 将净化树设为只读（目录 `0555`、文件 `0444`）；
- 复扫净化树，按实际可达记录计算收敛状态和发布结论。

命令退出码为 `0` 表示全部检查通过，`1` 表示发布门槛未通过，`2` 表示执行错误。

## 公开范围声明

推荐使用每行一条的记录格式：

```text
# <scope> <kind> <owner> <resource-or-glob>
public page page-team-01 pages/doc-001.html
public style docs-assets assets/docs.css
public script docs-assets assets/docs.js
public original docs-assets assets/logo.svg
internal debug-map build-team assets/docs.js.map
internal build-manifest release-engineering build-manifest.json
```

支持 `kind`：`page`、`style`、`script`、`debug-map`、`build-manifest`、`original`、`other`。资源路径为相对托管根的 POSIX 路径，支持 `*`、`**` 和 `?`。精确条目优先于 glob。

同时支持：

```text
[public]
pages/*.html kind=page owner=page-team

[internal]
assets/*.map kind=debug-map owner=build-team
```

以及 `scope=public resource=... kind=... owner=...`、YAML 风格条目和 JSON 数组。声明未匹配到任何托管资源的条目会出现在 `report.json` 的 `declaration.unmatchedEntries`。

`owners.json` 可选，用于补充声明没有给出的负责人；未显式传入 `--owners` 时，工具会自动尝试托管根下的 `build-manifest.json`、`asset-manifest.json` 或 `manifest.json` 中的 `owners`/`pages` 映射。显式负责人文件格式如下：

```json
{
  "owners": {
    "pages/doc-001.html": "page-team-01"
  },
  "pages": [
    { "path": "pages/doc-002.html", "owner": "page-team-02" }
  ]
}
```

## 清单与回查

每次审计输出：

- `segments.ndjson`：每个资源、每个字节区段一条记录，区段为左闭右开 `[byteStart, byteEnd)`；即使区段没有暴露也会保留，因此覆盖全部字节。
- `exposures.ndjson`：按资源、类别、起止偏移去重后的暴露清单。每条包含实际引用资源、文件内偏移、类别、模式、值预览、作用域、负责人、收敛状态、净化动作和归属来源。
- `report.json`：总量、类别/作用域/状态统计、逐资源汇总、声明匹配、公开树清单、零暴露指标、检查项和最终发布判定。
- `owner-tasks.md`：按负责人退修的页面任务；声明外暴露独立列在 “Review required (outside declaration)”，不会混入原件放行。
- `public-manifest.json`：最终公开树中可取得的资源及其 SHA-256。
- `performance.json`：吞吐、峰值 RSS、所选预算和中间区段记录峰值。

按资源名回查：

```bash
node dist/cli.js query \
  --report artifacts/audit-release \
  --resource pages/doc-071.html
```

返回该资源的区段记录、合并暴露明细和逐资源汇总。也可直接读取两份 NDJSON 做机器处理。

## 字段语义

- `byteStart`：文件内字节偏移，包含。
- `byteEnd`：文件内字节偏移，不包含。
- `redactionByteStart` / `redactionByteEnd`：净化副本实际抹除的范围；通常等于引用范围，`sourceMappingURL` 会扩大覆盖标记本身。
- `category`：
  - `debug-map`：`.map` 资源或 `sourceMappingURL` 引用；
  - `source-content`：`sourcesContent`，可还原源文件内容；
  - `internal-path`：构建根、bundler 源地址、`file://`、绝对工作区路径等；
  - `internal-preview`：loopback、内部域名、内部预览协议或预览路由。
- `scope`：`public`、`internal`、`undeclared`。
- `disposition`：
  - `resolved`：最终公开路径不可取得该记录；
  - `open`：最终公开路径仍可取得；
  - `review-required`：资源不在公开范围声明中；即使未发布，也不冒充已收敛。
- `attribution.sourceResource`：实际包含该字节区段的资源，不使用相邻资源推断。
- `action`：`publish`、`sanitize`、`remove`、`withhold`。

## 一致性与资源策略

- 扫描按资源名排序，记录按字节偏移和类别排序；清单不含时间戳，天然可重复。
- 每次区段读取同时带前后重叠。标记、取值或引用跨区段时只产生一条绝对偏移记录。
- 资源级已接受区段集合会消除跨窗口的重叠语义命中，例如内部 URL 与其内部路由不会被重复计数。
- 区段记录按自适应小批写入磁盘：每批上限为 `min(64, max(1, 2×资源数−2))`；再加上当前区段，保守中间记录峰值不超过资源总量两倍。
- 二进制资源也会覆盖扫描，但 symlink 被跳过，避免越过托管根。
- 单个 token/路径的检测上限为 32 KiB；超过此长度的标记不会被猜测截断，可通过增大 `--overlap-bytes` 并调整检测上限适配特殊构建。

## 退出策略

`report.json` 的 `release.allowed` 只有在以下检查全部通过时为 `true`：

- 分段与整文件记录无差异的验证结论来自 `compare` 命令；
- 最终公开树暴露数为 0；
- 公开树调试映射数、可还原源资源数、内部路径/预览资源数均为 0；
- 公开原件与声明的对称差比例不超过 3%；
- 无重复合并记录、无“已收敛但仍可达”记录；
- 声明外暴露全部保持 `review-required`；
- 逐资源汇总与明细一致、区段完整覆盖；
- 所选 12 MiB 或 48 MiB 资源组合同时满足吞吐、峰值 RSS 和中间记录上限。

任一项失败都会在 `release.reasons` 中给出具体检查名、期望值和实际值。
