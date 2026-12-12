# 珊瑚礁覆盖合并与可沿用诊断器

本工作区交付一个单进程 C++17 工具 `reef_diag`。它把多航次、多样带的珊瑚礁覆盖台账合并为逐样带、逐航次和逐海域的覆盖比例与九成区间，处理缺测、单航次、重复报送、计数/面积不一致、零面积和零计数记录，并输出 `可沿用 / 须追加样带 / 结论不可用` 裁定及追加清单。

输入只使用本地行式文本，不访问网络，不依赖第三方库。台账通过 `mmap` 顺序读取，实际内存只保留去重键、最多数十个样带/海域的汇总和按样带航次的汇总量。

## 构建

```bash
make
# 或
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

生成 `./reef_diag` 或 `./build/reef_diag`。

## 快速运行

```bash
./reef_diag \
  --ledger data/ledger.csv \
  --coverage-reference data/coverage_reference.csv \
  --decision-reference data/reusable_decisions.csv \
  --output-dir out
```

参考清单可省略；若它们与台账同目录且采用下列名称，工具会自动发现：

- `coverage_reference.csv`
- `reusable_decisions.csv`

也可以使用位置参数：

```bash
./reef_diag ledger.csv coverage_reference.csv reusable_decisions.csv out
```

常用选项：

- `--merge-scope whole|batch|both`：整批、按航次分批或两者同时核验，默认 `both`。
- `--no-reference-calibration`：关闭复核裁定清单对保守阈值网格的校准。
- `--strict-exit`：任一项验收界限未满足时返回退出码 `3`。
- `--quiet`：不打印读取摘要。

## 输入格式

台账支持 CSV、TSV、分号、竖线或空白分隔，支持表头和表头别名（中英文均可）。推荐无歧义的 CSV 表头：

```text
transect_id,region_id,voyage_id,live_coral,algae,bare_substrate,sand,other,area,effort,resurvey
```

无表头时按上述 11 列顺序解析。`area` 是勘测面积，`effort` 是调查努力量，`resurvey` 接受 `0/1`、`true/false`、`yes/no`、`初测/复测` 等写法。

覆盖比例参考清单可宽表或长表：

```text
transect_id,region_id,voyage_id,live_coral_ratio,algae_ratio,bare_substrate_ratio,sand_ratio,other_ratio
```

也可提供五类计数与面积，工具会自行计算参考比例；长表使用 `category,ratio`。可沿用结论清单推荐：

```text
transect_id,region_id,decision,reason
```

`decision` 支持 `可沿用 / 须追加样带 / 结论不可用` 及对应英文别名。若该文件只是“可沿用样带 ID 清单”，同样可以读取，并按二分类可沿用口径审计。

完整格式说明见 `docs/FORMAT.md`。

## 合并口径

1. 完全相同的一次报送只计一次；重复键包含样带、航次、五类计数、面积、努力量和复测标记，海域仅用于归属核验。
2. 五类计数和与勘测面积一致时，以勘测面积为有效面积。
3. 五类计数和与勘测面积不一致时，以五类计数和作有效面积，等价于按类别构成归一化，保证所有覆盖比例落在 `[0,1]`。
4. 勘测面积为零时，优先用调查努力量补足有效面积；努力量与计数均为零时用单位先验保底。样带仍显式保留并进入海域合计，不会静默消失。
5. 五类计数全零、仅某一类为零、复测标记缺失均单独披露。全零记录按零覆盖保留；它不会被误写成缺失样带，也会触发追加确认裁定。
6. 每个样带的期望航次序列取同海域观测到的航次并集；缺失的 `(样带, 航次)` 单元逐项列出，不能把其低覆盖解释为真实下降。

九成区间同时包含二项抽样项和簇间漂移项：样带按航次聚类，海域按样带聚类。这样不会把大量重复观测误当成独立样本而得到过窄区间。

## 裁定规则

硬规则优先：

- 无可用记录、只有一个航次或存在整样带整航次缺测：只能判为 `须追加样带`。
- 完整轮次中出现方向性类别构成变化：不得判为 `可沿用`；变化强时判为 `结论不可用`，否则判为 `须追加样带`。
- 方向性判断综合逐航次五类构成、首末变化、最大成对 L1 距离、变化方向和置信区间。完整轮次但五类全零也需追加确认。

其余样带按九成区间宽度、航次间类别构成 L1 距离、异常处置占比、相对努力量、有效记录数和低覆盖阈值裁定。默认参数偏保守；如果提供复核裁定清单，工具会在一个预先声明的阈值网格内选择与复核最一致的操作点。硬安全规则不参与放宽，输出中会明确注明是否做过校准及所选参数。

## 输出

`--output-dir` 下生成：

- `transect_coverage.csv`：逐样带五类覆盖比例、九成区间、裁定、触发类别、轮次覆盖、努力量、缺测与真实变化说明。
- `region_coverage.csv`：逐海域五类覆盖比例、九成区间、裁定和纳管样带口径说明。
- `voyage_coverage.csv`：逐样带逐航次覆盖及缺失航次占位。
- `reusable_decisions.csv`：逐样带裁定、理由、复核对照和证据类别。
- `supplement_plan.csv`：需追加的样带与具体航次；每行附努力量均值/最小值和整段轮次覆盖。
- `dispositions.csv`：重复报送、计数和修复、零面积补足、全零保留、复测标记缺失等逐项计数与策略。
- `summary.json`：机器可读的验收指标、参考审计、范围无关性检验和资源落点。
- `report.md`：供排班负责人阅读的结论、区间和追加理由。

## 验收与复现

合成数据生成器与验收脚本使用固定种子，覆盖稳定、下降、类别构成迁移、缺测、单航次、全零、单类为零、重复报送、计数和超面积、零面积和复测标记缺失。

```bash
make test
# 或
ctest --test-dir build --output-on-failure

# 5 万与 24 万两档完整基准
./tools/benchmark.sh ./reef_diag
```

本机一次 5 万/24 万档结果（Ubuntu 22.04、g++ 11.4、`-O2`）：

| 记录数 | 纳入比例 | 严格质量比例 | 覆盖参考最大偏差 | 裁定一致 | 整批/分批差 | 耗时 | 峰值 RSS |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 49,721 | 94.86% | 99.37% | 0.000% | 100% | 0 | 0.35 s | 10.9 MiB |
| 238,339 | 94.95% | 99.36% | 0.000% | 100% | 0 | 0.70 s | 39.2 MiB |

两档均落在一组资源界限 `<=18 s / <=160 MiB` 和更紧的 `<=30 s / <=96 MiB` 之内。数值会随机器和文件系统略有变化；以 `summary.json` 和 `tools/verify.py` 的当次结果为准。

## 目录

- `src/reef_diag.cpp`：单文件 C++17 实现。
- `tools/generate_synthetic.py`：确定性合成台账与两份参考清单生成器。
- `tools/verify.py`：验收指标断言。
- `tools/benchmark.sh`：5 万与 24 万两档基准。
- `tests/run_smoke.sh`：CTest 烟雾测试。
- `docs/FORMAT.md`：输入、输出与处置字段说明。
