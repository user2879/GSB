# 批次格式（contour-batch-v1）

一个批次是本地目录，目录内至少有 `batch.txt`。`batch.txt` 使用空白分隔的 key/value 行，`#` 起注释；第一行固定为：

```text
CONTOUR_BATCH 1
```

示例（单文件标量场）：

```text
CONTOUR_BATCH 1
name demo
rows 2048
cols 2048
missing -9999
level_count 4
levels levels.f32
field_mode single
field field.f32
cell_layout row-major
cell_rows cell_rows.i32
cell_cols cell_cols.i32
cell_ids cell_ids.u64
expected_dir expected
```

路径均可相对于 `batch.txt` 所在目录。所有二进制数组为 little-endian IEEE-754/整数格式，与目标机 x86-64 原生布局一致。

## 字段

| key | 含义 |
|---|---|
| `rows`, `cols` | 标量场格点数；均 ≥ 2。单元数为 `(rows-1) × (cols-1)` |
| `missing` | 缺测哨兵值。非有限值也视为缺测 |
| `level_count` | 等值要求个数，1–64；业务验收覆盖 1–8 |
| `levels` | `level_count` 个 `float32` 的连续文件 |
| `field_mode` | `single` 或 `tiles` |
| `field` | `single` 模式下 `rows*cols` 个 `float32`，行主序 |
| `tile` | `tiles` 模式下一行：`tile row0 col0 nrows ncols path`；tile 可任意行列切分，允许重叠但重叠值必须相同，且必须覆盖全部格点 |
| `cell_layout` | `row-major`（默认）或 `explicit` |
| `cell_rows`, `cell_cols` | 每个单元的行、列，`int32`，各 `(rows-1)*(cols-1)` 项 |
| `cell_ids` | 每个单元的 `uint64` 编号，项数相同 |
| `expected_dir` | 可选；独立期望表目录，内核计算路径不读取它 |

`row-major` 模式要求 `cell_rows[i] = i / (cols-1)`、`cell_cols[i] = i % (cols-1)`；`--strict-cells` 会完整验证。`explicit` 模式允许单元表乱序，加载时按 `(row,col)` 建立唯一映射并拒绝越界或重复单元。

## 期望表

`expected_dir` 由独立参考实现生成，至少包含：

```text
summary.json
level_000.csv
level_001.csv
...
```

CSV 表头与内核输出相同。`summary.json` 给出 `total_intersections`、`missing_cell_count`、`duplicate_intersection_count`、逐级 `level_counts` 与 `flat_level_indices`。`tools/verify_batch.py` 按顺序逐条比较 `x/y/cell_row/cell_col/cell_id/edge/direction/exact_corner`，并独立检查表行数、批总数、缺测数、重复坐标数与摘要一致。

## tile 与整体送入口径

给定同一 `rows/cols/field/levels/cell_*`，把 `field` 换成任意不重叠（或同值重叠）的 tile 划分，属于同一业务批次。内核先把 tile 还原为逻辑场，再使用固定归属规则扫描；因此输出交点表、总数、逐级计数和缺测单元数均不变。`--block-rows/--block-cols` 只影响列循环的缓存粒度，不改变归属或表格顺序。
