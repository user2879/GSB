# Seedlab Kernel — 种子活力长期观测估计内核

`seedlab-kernel` 是一个确定性、无网络依赖的 C++17 命令行内核。它读取多个种子批次的逐日发芽计数、当日抽样粒数、累计保存天数和温度档，输出批次活力点估计、不确定区间、因果逐日序列、排序、换档/中断事件、补样清单以及参考值对照指标。

内核不把独立全量复核参考值用于估计；参考值只在计算完成后用于 `summary.json`、`batch_estimates.csv` 和 `ranking.csv` 中的偏差/覆盖/排序评价。

## 能力与边界批次

- 数十至 200 个批次，每批次 90–365 天观测；压力 profile 实测 200 批、68,520 行、223 次换档事件、210 次中断事件。
- 全零计数批次：使用抽样分辨率零点估计，并将逐日序列保持在同一极小量级。
- 末期连续全部发芽：检测末尾全发芽后缀并输出 `late_full_germination` 事件和标志。
- 抽样粒数换档：跨档位累计 `germinated / sample_size`，不重置口径；输出 `sample_scale_change` 事件、换档观测日和前后粒数。
- 中途停测后续测：按时间坐标计算缺口，输出 `observation_interruption` 事件、中断区间和缺口天数；续测前后仍使用同一累计口径。
- 仅观测一日：使用 Jeffreys 后验均值和非退化 Wilson/保守区间。
- 输入行或文件顺序改变时，排序、数值、区间、排序和清单保持一致；`tools/check_order.py` 会做字节级比对。

## 环境与构建

要求：

- Linux/WSL Ubuntu，g++ 支持 C++17（开发环境实测 g++ 11.4；题面环境提供 g++ 13 亦可）
- CMake ≥ 3.16（实测 3.22）
- GoogleTest 系统包（可选；找不到时只构建内核）
- Python 3 标准库（仅用于生成夹具和独立验收脚本）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel "$(nproc)"
ctest --test-dir build --output-on-failure
```

仓库自带一个小型确定性夹具，可在不运行完整生成脚本的情况下立即试跑：

```bash
./build/seedlab-kernel \
  --observations examples/sample/observations.csv \
  --reference examples/sample/reference.csv \
  --output-dir work/example-out
python3 tools/acceptance.py \
  --observations examples/sample/observations.csv \
  --reference examples/sample/reference.csv \
  --output-dir work/example-out \
  --expected-resample examples/sample/expected_resample.txt
```

一键执行构建、单元测试、混合夹具验收、顺序不变性和最大规模压力验收：

```bash
./tools/verify.sh
```

`verify.sh` 的生成物位于 `work/verify/`，该目录已加入 `.gitignore`。

## 标准输入格式

推荐使用 UTF-8 CSV，表头如下：

`observations.csv`

```csv
batch_id,sequence,storage_days,germinated_count,sample_size,temperature_band
B001,1,1,373,500,20
B001,2,2,375,500,20
```

字段含义：

- `batch_id`：批次编号。
- `sequence`：文件中的观测序号；当没有明确日期/观测日时可作为辅助顺序。
- `storage_days`：累计保存天数，也是首选时间坐标。
- `germinated_count`：当日发芽粒数。
- `sample_size`：当日抽样粒数，必须为正整数。
- `temperature_band`：测定温度档，只记录在输出中，不参与排序口径切换。

`reference.csv`

```csv
batch_id,reference_value,category,span_days
B001,0.936945,normal,300
BZ001,0.000169,zero,90
```

- `reference_value` 支持 `[0,1]` 小数或 `0–100` 百分数。
- `category` 和 `span_days` 可供验收脚本分组；内核本身不依赖它们计算。

解析器还兼容常见中英文表头、TSV、JSON/JSONL、键值文本和日期字段，并可接受文件或目录。目录发现会跳过 `.git`、`build`、`node_modules`、`__pycache__` 等目录；文件名含 `reference`、`ref_`、`ground_truth`、`参考`、`复核` 等标记的文件会被识别为参考文件。

## 命令行

显式文件：

```bash
./build/seedlab-kernel \
  --observations data/observations.csv \
  --reference data/reference.csv \
  --output-dir work/out
```

位置参数也可：

```bash
./build/seedlab-kernel data/observations.csv data/reference.csv work/out
```

传入只含观测和参考文件的目录时：

```bash
./build/seedlab-kernel data-dir data-dir work/out
```

主要可调门槛：

```text
--confidence <0..1>                 区间置信度，默认 0.95
--min-observation-days <n>          常规最少观测日数，默认 30
--min-total-samples <n>             最少累计抽样粒数，默认 1000
--min-median-sample <n>             中位抽样粒数门槛，默认 50
--min-post-shift-days <n>           最近一次换档后最少观测日，默认 10
--min-post-shift-samples <n>        最近一次换档后最少抽样粒数，默认 200
--zero-sparse-sample <n>           全零批次“抽样偏少”中位粒数阈值，默认 100
--interruption-gap-days <n>         中断缺口阈值，默认 2 个缺失日
```

使用 `--help` 查看完整帮助。

## 输出文件

所有 CSV 均为确定性输出，数值默认保留 10 位小数。

- `batch_estimates.csv`：按 `batch_id` 排序的批次汇总；含 `rank`、估计、区间、观测数、累计计数/抽样、抽样粒数分位数、跨度、五类边界标志、事件计数、换档后积累量、补样标志、原因、参考值、绝对误差和覆盖标志。
- `daily_series.csv`：按批次和时间排序的逐日序列；含当日计数/粒数、原始率、当日估计、Wilson 区间、`regime_id`、`scale_change`、`interruption_before` 和 `gap_days`。
- `ranking.csv`：按估计降序、批次 ID 升序排列的排名，并列时使用确定性 ID 兜底。
- `resample_list.csv`：所有 `needs_sampling=true` 的批次及具体原因。
- `events.csv`：`sample_scale_change`、`observation_interruption`、`late_full_germination`、`zero_count_run` 事件；换档事件记录 `observation_index`、`day`、`from_sample`、`to_sample`，中断事件记录恢复日、区间起止和缺口天数。
- `summary.json`：批次/行数、内核计时、`getrusage(RUSAGE_SELF)` 峰值 RSS，以及 MAE、覆盖率、Kendall τ-b 和覆盖数。

## 统计口径

1. 每行视为二项观测 `k_i / n_i`；有效行按日期/保存天数/显式日/源顺序稳定排序。
2. 逐日点估计使用累计 Jeffreys 后验均值：
   `estimate_t = (Σk + 0.5) / (Σn + 1)`，并截断到 `[0,1]`。
3. 样本粒数换档或中断后不重置累计量；抽样粒数变化只改变精度，不改变活力口径。
4. 逐日区间为 Wilson 区间。最终批次区间在 Wilson 基础上加入 Pearson 过离散膨胀和保守模型余量 `0.010 + 0.020 / sqrt(rows)`，用于覆盖结构化边界序列。
5. 全零批次最终点估计采用 `1 / (Σn + 1)`，并将其逐日序列置为同一稳定值；最终区间仍给出非退化不确定性。
6. 排名使用 tie-aware Kendall τ-b；参考值或估计值相等时按 τ-b 分母处理。
7. 内核不使用多线程、随机数或当前时间参与计算，因此相同记录的输出与处理顺序无关。

## 补样清单策略

默认将以下任一条件成立的批次列入 `resample_list.csv`：

- 只有 1 个观测日。
- 全部计数为 0，且中位当日抽样粒数小于 `--zero-sparse-sample`（默认 100）。
- 存在抽样档位变化，且最近一次换档后包含换档当日在内的观测少于 10 个，或换档后累计抽样少于 200 粒。
- 观测日数少于 30（仅一日批次由专门规则覆盖）。
- 累计抽样粒数少于 1000。

中断事件只用于标注缺口区间并保证续测前后同口径累计；它本身不构成补样条件。若中断批次同时触发上述观测史、累计样本或换档后积累门槛，才会进入清单。

原因字段使用 `|` 连接，便于程序筛选。已达到上述策略的批次不会出现在清单中。

## 独立验收工具

### 混合类别夹具

```bash
python3 tools/generate_dataset.py --out work/fixture --batches 180 --seed 31
python3 tools/acceptance.py \
  --observations work/fixture/observations.csv \
  --reference work/fixture/reference.csv \
  --output-dir work/fixture-out \
  --run-kernel
```

`tools/acceptance.py` 仅使用 Python 标准库，独立重算：

- 总体及末期全发芽、中断等类别 MAE；
- 最短/最长 90+ 天跨度组 MAE 比值；
- 参考值覆盖率和一日批次区间宽度；
- 全批次及 365 天子集 Kendall τ-b；
- 全零批次零点带和漂移；
- 每个换档事件的当日跳变、随后 10 个观测点内 3% 回落和标注完整性；
- 排名顺序、补样集合与政策一致性、强制覆盖类别；
- 可选子进程墙钟时间和 `RUSAGE_CHILDREN` 峰值 RSS。

常用资源档位：

```bash
# 第一档：12 s / 384 MiB
python3 tools/acceptance.py --time-limit 12 --rss-limit-mib 384 ...

# 第二档：24 s / 320 MiB
python3 tools/acceptance.py --time-limit 24 --rss-limit-mib 320 ...
```

验收脚本默认在所有阈值满足时退出 0，否则退出 1，并可通过 `--report report.json` 输出逐项结果。

### 顺序不变性

```bash
python3 tools/check_order.py \
  --observations work/fixture/observations.csv \
  --reference work/fixture/reference.csv \
  --baseline-output work/fixture-out
```

该工具会生成两个确定性洗牌副本，重跑内核并逐字节比较五个 CSV。

### 最大规模压力夹具

```bash
python3 tools/generate_stress.py --out work/stress --seed 20261211
python3 tools/acceptance.py \
  --observations work/stress/observations.csv \
  --reference work/stress/reference.csv \
  --output-dir work/stress-out \
  --run-kernel --time-limit 12 --rss-limit-mib 384
```

## 本机自测结果

以下为仓库自带确定性生成夹具上的结果，用于回归验证，不是官方隐藏数据成绩：

| Profile | 规模 | MAE | 覆盖 | Kendall τ-b | 端到端墙钟 | 峰值 RSS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 混合五类，seed 31 | 180 批 / 35,953 行 | 0.004031 | 100% | 0.980934 | 0.748 s | 29.5 MiB |
| 最大密度压力，seed 20261211 | 200 批 / 68,520 行 | 0.002051 | 100% | 0.987054 | 1.352 s | 51.3 MiB |

最终策略下，混合夹具的 `resample_list.csv` 为 30 个批次，与生成器 `expected_resample.txt` 的集合完全一致；压力夹具清单为 40 个批次，均来自一日、稀疏全零、换档后积累不足或全局样本量门槛。14 个 GoogleTest 用例全部通过。

额外随机种子 7、42、2026 和 40 批次小样本 profile 均通过同一验收脚本；洗牌顺序比对在混合与压力 profile 上均字节一致。

## 代码结构

```text
include/seedlab/   领域类型、解析器、统计、内核、指标、输出接口
src/               C++17 实现和 CLI
tests/             GoogleTest 解析器、内核、指标测试
tools/             夹具生成、独立验收、顺序检查和 verify.sh
```
