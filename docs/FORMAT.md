# 输入输出格式与业务口径

## 坐标与相交

所有起止坐标为 64 位有符号整数，按闭区间解释：

```text
overlap(a, b) = max(a.start, b.start) <= min(a.end, b.end)
```

恰好共享一个端点时成立；`start > end` 的输入会报错。当前默认链方向不参与相交：
`--strand-policy any`。可显式选择：

- `same`：同方向相交；`.` 视为通配方向；
- `opposite`：相反方向相交；`.` 视为通配方向。

## `strains.tsv`

必需列（列序可换，名称大小写不敏感）：

| 列 | 说明 |
| --- | --- |
| `strain_id` | 批内唯一菌株标识 |
| `medium` | 培养基条件标识 |
| `registered_interval_count` | 该菌株声明的区间行数，可为 0 |

空区间菌株必须保留一行 `registered_interval_count=0`。若实际区间行数与声明值不一致，
加载失败并报告菌株标识，避免把截断数据误当成空区间。

## `intervals.tsv`

| 列 | 说明 |
| --- | --- |
| `strain_id` | 必须引用 `strains.tsv` 中的菌株 |
| `interval_id` | 区间标识；缺列时自动生成 `<strain_id>#<序号>` |
| `start` | 闭区间起点，整数 |
| `end` | 闭区间终点，整数 |
| `strand` | `+`、`-`、`.`；可省略 |

## `targets.tsv`

| 列 | 说明 |
| --- | --- |
| `target_id` | 目标区间标识 |
| `medium` | 条件标识，用于关联菌株 |
| `condition_version` | 培养基条件版本标识 |
| `target_version` | 目标区间集合版本标识 |
| `start` / `end` | 闭区间起止 |
| `strand` | 方向，可省略 |

同一培养基的所有目标行必须使用相同的两个版本字段；不同培养基可有各自版本。

三张表都支持 Tab、逗号或分号分隔，首行必须是表头，`#` 开头的注释行会忽略。
UTF-8 BOM 和 CRLF 也可直接读取。

## 结果口径

对每个菌株：

```text
registered_interval_count = 声明的登记区间数
unique_interval_count     = 去重后的坐标+方向组合数
candidate_target_ids      = 与任一菌株区间相交的所有不同目标标识
candidate_interval_ids    = 与任一目标区间相交的所有不同菌株区间标识
target_candidate_count    = |candidate_target_ids|
interval_candidate_count  = |candidate_interval_ids|
intersection_cardinality  = target_candidate_count       # 默认
                          = interval_candidate_count     # --cardinality-side strain
```

菌株排序键为 `(-intersection_cardinality, strain_id)`。两个候选标识数组均升序去重。
同一份菌株在整批、反序、拆分提交中，逐株的基数、成员集合、状态和版本字段相同；
只有批内 `rank` 与批级摘要属于批次上下文。

## 输出文件

输出目录由 `--out` 指定，包含：

- `strains.jsonl`：逐株完整记录，按排名排列；
- `strains.tsv`：逐株表格主清单；
- `ranking.tsv`：带 `rank` 的候选排名；
- `candidate_targets.tsv`：`strain_id, target_id` 展开成员；
- `candidate_intervals.tsv`：`strain_id, interval_id` 展开成员；
- `strain_index.tsv`：菌株标识、排名、基数、状态索引；
- `summary.json`：机器可读批级摘要；
- `summary.txt`：人工可读批级摘要。

`strains.jsonl` 的核心字段：

```json
{
  "strain_id": "S000001",
  "medium": "MEA-LARGE",
  "status": "normal",
  "registered_interval_count": 512,
  "unique_interval_count": 512,
  "target_condition_found": true,
  "condition_version": "MEA-LARGE@condition-v7",
  "target_version": "MEA-LARGE@target-set-r11",
  "intersection_cardinality": 183,
  "cardinality_side": "target",
  "candidate_target_count": 183,
  "candidate_interval_count": 321,
  "candidate_target_ids": ["MEA-LARGE_T0000", "..."],
  "candidate_interval_ids": ["G000777_0000", "..."]
}
```

## 直接回查

```bash
build/strain_screen query --results work/results/large --strain-id S000777
```

命令扫描 `strains.jsonl` 并原样输出该菌株记录；不存在时退出码为 3。结果是判定与
成员集合的唯一来源，不依赖摘要中的聚合值。

## 独立参考

`tools/generate_corpus.py` 同时写出 `reference.tsv`。它使用合并区间并集与二分查找，
与 C++ 内核的目标遍历实现相互独立。`tools/verify_results.py` 逐株比较：

- 状态、登记数、唯一区间数、版本与基数；
- 目标候选成员集合；
- 菌株区间候选成员集合；
- 结果排序与候选标识升序；
- 摘要状态计数、处理数与静默跳过数。

比较按集合进行，同时检查输出数组已排序且无重复成员。

