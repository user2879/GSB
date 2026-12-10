# 颜料层样块评分与校准复核内核 `pigment_eval`

面向绘画修复实验室「颜料层样块材质判别」的本机长期评估内核。输入为按批次组织的样块概率向量、真实材质标签与样本权重；输出每批多类评分、逐类校准区间、全类别对粗类合并复核、批内/跨批样块重复审计、需复核清单与三分类汇总，并可直接与实验室独立参考口径及修复研究员手工复核结论逐项比对。

- 纯 C++17、零第三方依赖，自带零依赖 JSON 解析/序列化器。
- 覆盖 80–300 批、每批 20–4000 条、材质类别数 6–12 的全部题面异常形态。
- 配套确定性语料生成器、Python 标准库独立参考与 33 项端到端验收；最近一次完整验收 `33/33` 通过。

## 业务要求与实现/验收对应

| 业务要求 | 内核实现 | 验收证据（`runtime/acceptance-report.json`） |
|---|---|---|
| 1. 评分与校准量同独立依据偏差 ≤1e-6、不一致批次为 0；support 0/1 类别显式不可评估且与手工结论一致 | `src/core.cpp` 加权统计与稀疏判定；`src/main.cpp` 参考/手工比对，不一致分别以退出码 3/4 返回 | 300/300 批匹配；最大评分误差 1.61e-15；手工复核 2948/2948；检查 2、3、14–16 |
| 2. 细类合并粗类后与直接重算 ≤1e-6；合并边界不变量 0 违规；合并不改变其余类别评分 | 全部类别对生成 `merges`，合并概率 `p_a+p_b` 后按粗标签直接累加；边界使用类条件质量分 | 原始数据独立重算 10996 个类别对、违规 0、最大误差 1.67e-15；检查 6 |
| 3. 整批权重乘 9 档常数（1e-6…1e6）后评分差 ≤1e-9、区间端差 ≤1e-6；零权重计入计数但不评分；极小权重和全缩放有限 | 所有统计按权重和归一化，公共常数在比值中抵消；CLI 提供 `--weight-scale` | 最大评分差 6.00e-15、区间端点差 1.28e-15；10 次完整进程均有限；检查 19–30 |
| 4. 精确 0/1 记录与全批概率相同批次给出有限、不越界校准量；恒定批标为无法分辨且仍有确定评分 | 全程不使用对数；区间裁剪到 `[-1,1]`；输出 `probability_constant` 与 `discrimination` | 295 个含极端记录批、8 个恒定概率批全部与参考一致；检查 13、18 |
| 5. 300 批累积顺序评估始终 ≤1e-6；第 200–300 批方向一致率 100%；后 100 批无单向累计偏移 | 批间无评分累加状态，唯一跨批状态是样块 ID 集合 | 方向一致 100/100；误差斜率 4.38e-19/批；累计误差 ≤2.0e-15；检查 31、32 |
| 6. 单次全量满足两档资源组合之一，且不放宽界限、不丢数据 | 逐文件流式解析、单批 DOM 即用即释；`getrusage` 峰值 RSS 写入结果 | 基线 4.84 s / 94.5 MiB（两档均满足）；10 次运行最大 5.19 s / 106.8 MiB，全部满足 8 s/180 MiB；检查 1、33 |
| 7. 输出需复核批次/类别清单；可用、需复核、不可判计数之和等于批次总数 | `review_queue` 五段清单、`classification` 三列表、`summary.classification_counts` 闭合 | usable 87 / review 211 / undeterminable 2，合计 300；检查 7–13 |
| 8. 给出各批有效计数与重复条目计数；重复不造成超界偏差；汇总明确批次总数与有效计数关系 | 按 `sample_id` 计数 + 全载荷签名去重；跨批 ID 集合审计；`count_closure` | 461694 = 460869 有效 + 825 重复；跨批重复行 281799；检查 4、5、8 |

上表数字来自仓库自带确定性语料（种子 `20261211`、300 批）的最近一次完整验收；真实同构数据包可直接替换输入目录复跑。

## 目录结构

```text
CMakeLists.txt              CMake 构建：pigment_core 静态库 / pigment_eval / pigment_tests
Makefile                    make build | test | acceptance | clean
include/pigment/core.hpp    核心数据结构与 API 声明
include/pigment/json.hpp    零依赖 JSON 解析与序列化
src/core.cpp                批次发现/宽松解析、加权统计、校准区间、合并复核、重复审计、分类、JSON 序列化
src/main.cpp                CLI、流式逐批评估、资源统计、内核侧参考与手工复核比对
tests/test_core.cpp         178 项单元断言（CTest）
tools/generate_corpus.py    确定性语料生成器（覆盖题面全部异常形态）
tools/build_reference.py    独立 Python 标准库参考口径
tools/acceptance.py         33 项端到端验收，写 runtime/acceptance-report.json
runtime/acceptance-report.json  最近一次验收机器可读报告
```

`build/`、`build-*/`、`runtime/` 均在 `.gitignore` 中；验收工作目录默认为 `runtime/acceptance/`（含生成语料、独立参考与各次缩放结果，可由验收脚本重建）。

## 构建与测试

环境：Linux/WSL Ubuntu，g++ 支持 C++17（实测 11.4.0），CMake ≥ 3.16（实测 3.22.1），GNU Make；Python 3 仅工具脚本需要，C++ 内核运行不需要任何第三方库。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或：make build && make test
```

单元测试覆盖加权 Brier/质量分手算值、校准区间与裁剪、support 0/1 判定、权重缩放不变性、合并边界与直接重算、批内/跨批 ID 计数、JSON 字段别名解析。当前结果为 `pigment_tests: 178 checks, 0 failures`，CTest `1/1` 通过；全新 `build-verify` 目录同样通过。

## 一键验收

```bash
make acceptance
# 等价于：python3 tools/acceptance.py
```

验收流水线（本机约 90 秒，仅依赖 Python 标准库）：

1. 配置并构建内核、运行 CTest；
2. 生成 300 批确定性语料到 `runtime/acceptance/input/`（461,694 条记录，K∈[6,12]，每批 27–3999 条）；
3. 运行 `tools/build_reference.py` 生成独立 `reference.json`；
4. 基线运行 `pigment_eval`（同时挂参考与手工复核），逐值比对；
5. 直接从原始批次文件独立重算计数、跨批 ID 与全部 10,996 个类别对合并关系；
6. 以 9 个缩放因子 `10 ** (-6 + 12*i/8)`（覆盖 1e-6 至 1e6）各执行一次完整评估；
7. 校验第 200–300 批相邻方向一致率与后 100 批无单向累计偏移；
8. 校验复核清单、三分类计数闭合与资源双档；
9. 写出 `runtime/acceptance-report.json`；任一检查失败即非零退出。

可选参数：`python3 tools/acceptance.py --batches 300 --seed 20261211 --build-dir build --work-dir runtime/acceptance [--no-build] [--no-tests]`。

## 快速手工链路（小规模 smoke）

```bash
D=/tmp/pigment-demo
python3 tools/generate_corpus.py --out "$D/input" --batches 24 --seed 20261211 --max-records 400
python3 tools/build_reference.py --input "$D/input" --reference "$D/input/reference.json"
./build/pigment_eval \
  --input "$D/input" \
  --output "$D/result.json" \
  --reference "$D/input/reference.json" \
  --manual-reviews "$D/input/manual_reviews.json"
```

成功时 stdout 输出摘要，例如：

```text
PIGMENT_EVAL_OK batches=24 records=9236 usable=3 review=19 undeterminable=2 \
ref_mismatch=0 review_mismatch=0 elapsed=0.10s peak_rss=11.1MiB output=...
```

## 输入目录契约

`--input` 接受单个批次文件或目录。目录模式递归收集 `.json`/`.jsonl`/`.ndjson`，跳过 `build`、`build-*`、`output(s)`、`results`、`__pycache__`、`.git`、`node_modules` 等目录，并自动排除 `reference.json`、`manual_reviews.json`、`reviews.json`、`manifest.json`、`result.json`、`report.json`、`acceptance-report.json` 及 `reference*`、`manual_review*`、`scale-*` 等元文件。批次按 `order`、`batch_id`、`source_file` 排序后依次评估。

批次文件（生成器 schema 为 `pigment-batch/1`，同构真实数据支持下列别名）：

- 批次标识：`batch_id`（别名 `id`/`batchId`/`name`，缺省取文件名）；顺序 `order`（别名 `index`/`batch_index`/`batchIndex`/`sequence`/`seq`/`position`，缺省按排序后序号）。
- 类别表：`categories`（别名 `classes`/`category_names`/`labels`/`material_categories`/`class_names`），字符串数组；缺省时按概率向量维度生成 `class_0..K-1`。
- 记录数组：`records`（别名 `samples`/`items`/`rows`/`entries`/`data`）。同时支持顶层为批次数组、`{"batch": {...}}`/`{"data": {...}}` 包裹、JSONL 每行一个批次。
- 每条记录字段：
  - `sample_id`（别名 `sampleId`/`id`/`sample`/`record_id`/`uid`）；缺失时使用行内占位 ID `__row_<i>`，不计入重复；
  - `probabilities`（别名 `probs`/`prob`/`p`/`scores`）：数值数组、键值对象或空格分隔字符串；长度须等于 K 且全部有限；
  - `label`（别名 `true_label`/`trueLabel`/`category`/`true_category`/`y`/`target`/`ground_truth`/`class`）：0-based 整数索引，或可在类别表中按名解析的字符串；
  - `weight`（别名 `sample_weight`/`sampleWeight`/`w`/`importance`/`count_weight`）：缺省为 1；零权重行计入 `record_count` 与类别 `support_count`，但不进入权重和。

独立参考 `reference.json`（由 `tools/build_reference.py` 产出；实验室既有依据同构即可）：顶层 `{"batches": [{"batch_id", "status", "batch_evaluable", "brier_score", "quality_score", "categories": [{"category_index", "evaluable", "brier", "calibration_bias", "interval_low", "interval_high"}], "merges": [{"a", "b", "merged_brier", "merged_quality", "within_bounds"}]}]}`。内核按 `batch_id` 匹配，数值容差固定 `1e-6`；未显式传 `--reference` 时自动探测 `<input>/reference.json`，可用 `--no-reference` 关闭。

手工复核 `manual_reviews.json`：`{"reviews": [{"batch_id", "expected_status": "usable|review|undeterminable", "categories": [{"category_index": 0, "expected_evaluable": true}]}]}`（类别也可用 `category` 名称）。同样自动探测 `<input>/manual_reviews.json`，可用 `--no-manual-review` 关闭。

CLI 选项：`--input PATH`、`--output PATH`（第二个位置参数亦可）、`--reference PATH`、`--manual-reviews PATH`、`--weight-scale S`（对全部样本权重乘常数）、`--no-reference`、`--no-manual-review`、`--quiet`、`-h/--help`。存在参考不一致时进程退出码为 3，存在手工复核不一致时为 4，便于平台编排判定。

## 评分与校准口径

设批次有 K 个类别、n 条记录；记录 i 的概率为 `p_ik`，真实标签 one-hot 为 `y_ik = 1[y_i=k]`，有效权重 `w_i` 为原始权重乘以 `--weight-scale`（仅有限且 `w_i>0` 进入累加），权重和 `W = Σ_i w_i`。

- 多类加权 Brier：`B = Σ_i w_i Σ_k (p_ik − y_ik)^2 / W`；质量分 `quality_score = clamp(1 − B/2, 0, 1)`。
- 类别 k 的 one-vs-rest Brier 与校准偏差：`B_k = Σ_i w_i (p_ik − y_ik)^2 / W`，`C_k = Σ_i w_i (p_ik − y_ik) / W`；`C_k` 为正表示平均预测概率高于真实指示（高估）。
- 有效样本量：`N_eff = W^2 / Σ_i w_i^2`，下限取 1；标准误 `SE_k = sqrt(max(0, B_k − C_k^2) / max(1, N_eff))`。
- 校准区间：端点为 `C_k ± z·SE_k`，其中 `z = 1.959963984540054`（约 97.5% 双侧），计算后分别裁剪到 `[-1, 1]`，保证有限且不越界。
- 稀疏类别：`support_count` 统计该类真实标签的全部条目（含零权重行）。`support=0` 记 `support_zero`，`support=1` 记 `support_one`；支持数 ≥2 但该类正权重和为 0 记 `zero_class_weight`。三类均 `evaluable=false`，该类全部数值字段输出 `null` 并进入 `review_queue.non_evaluable_categories`，批次置 `review`，与研究员手工判定一致。
- 权重和异常：`W` 非有限记 `nonfinite_weight_sum`；`W ≤ 0`（如整批零权重）记 `zero_weight_sum`；两类批次 `status=undeterminable`，批评分与全部类别数值为 `null`，列入 `review_queue.tiny_or_nonfinite_weight_batches`。
- 极小权重和：`0 < W < 1e-6` 标记 `tiny_weight_sum`，批次仍输出有限确定评分（归一化口径成立），状态为 `review`；阈值见 `include/pigment/core.hpp` 的 `Options::tiny_weight_sum`。
- 极端概率记录：概率恰为 0 或 1 时只做加减与平方，不使用对数，因此不会产生 NaN/Inf；含此类记录的批次列入 `review_queue.extreme_probability_batches`，`reasons` 含 `extreme_probability_records`，评分照常与独立依据比对。
- 恒定概率批次：批内所有概率向量逐分量相同则 `probability_constant=true`、`discrimination="indistinguishable"`，仍输出确定的 `brier_score`/`quality_score` 与非稀疏类校准量，批次状态为 `review`。

**权重缩放不变性**：上述统计均为同阶加权和之比。`w_i → c·w_i` 时 `W → cW`、`Σw² → c²Σw²`，故 `N_eff`、`B_k`、`C_k` 与区间端点全部不变；多类 Brier 同样不变。语料本身还内置整批原始权重常数（`1e3`、`1e-2`、`2.5`、`0.5`、`10`，以及极小权重批的 `1e-10`），归一化消除批次常数，保证跨批评分可比。

## 类别合并口径与边界不变量

对任意类别对 `(a, b)`：

- 合并概率 `q_i = p_ia + p_ib`，粗类真实标签 `z_i = 1[y_i∈{a,b}]`；其余类别概率与标签不变。
- 合并后多类 Brier 按粗口径直接累加：`B_ab = [Σ_i w_i (Σ_{k∉{a,b}} (p_ik−y_ik)^2 + (q_i−z_i)^2)] / W`，输出 `merged_brier` 与 `merged_quality = clamp(1−B_ab/2,0,1)`；该结果与「按粗类真实标签和合并后概率直接计算」同口径，验收最大误差 1.65e-15。
- 边界关系使用类条件质量分：`S_c = clamp(1 − Σ_{i:y_i=c} w_i(1−p_ic)^2 / W_c, 0, 1)`；合并对 `S_ab = clamp(1 − Σ_{i:y_i∈{a,b}} w_i(1−q_i)^2 / (W_a+W_b), 0, 1)`；按类权重的加权下界 `L = (W_a S_a + W_b S_b)/(W_a+W_b)`（权重为 0 的一侧不计），上界为 1。内核以 `L−1e-12 ≤ S_ab ≤ 1+1e-12` 判定 `within_bounds`，违反则 `violation=true`、写入 `review_queue.merge_violations` 并将批次置 `review`。若两侧类权重均为 0，`bound_available=false`，该对不做边界判定且不算违规。
- 合并是只读派生视图：`categories_detail` 的逐类结果由独立累加器生成，合并循环不回写任何类别分值；每个合并对象的 `unchanged_category_indices` 明确列出未合并类别索引。

## 跨批可比性与重复计数

- 内核逐批独立求值，**不维护任何跨批评分或累加状态**；批次累积顺序不会引起评分漂移。唯一跨批状态是样块 ID 集合，仅用于重复审计。
- 批内计数：`record_count` 为解析到的全部行数（含零权重行、重复行、极端记录）；`effective_sample_count` 为批内去重后的 `sample_id` 数（缺失 ID 的行各占唯一占位 ID）；`duplicate_entry_count = record_count − effective_sample_count`；`exact_duplicate_entry_count = record_count − 不同全载荷签名数`（签名覆盖 ID、标签、权重与全部概率位）。
- 汇总闭合关系写入 `summary.count_closure`：`record_count == effective_sample_count + duplicate_entry_count`，`holds` 为布尔值。
- 跨批审计：`cross_batch_repeated_record_count` 统计 ID 曾在更早批次出现的记录行数（按排序后顺序）；`cross_batch_repeated_unique_id_count` 为该批涉及的不同重复 ID 数；`unique_sample_id_across_batches` 为全语料不同样块 ID 总数。
- 重复条目**按原始条目全部参与加权评分**，与独立参考同口径，不做静默去重；计数只用于审计与补采样安排，因此重复不会造成超过浮点舍入的评分偏差。

## 输出 `result.json` 结构

顶层字段：`schema`（固定 `pigment-eval/1`）、`tool`、`cli`（实际输入/输出/参考/复核路径与缩放因子）、`resource`、`summary`、`review_queue`、`classification`、`batches`。

- `resource`：`elapsed_seconds`（`CLOCK_MONOTONIC` 内核计时）、`peak_rss_kib` 与 `peak_rss_mib`（Linux 下 `getrusage(RUSAGE_SELF).ru_maxrss`，单位 KiB）、`rss_source`、`timer`。
- `summary`：总量计数与 `count_closure`、`status_counts`、`classification_counts`（`usable`/`review`/`undeterminable`/`sum`/`consistent`）、`reference_check`（匹配批数与六类最大误差、容差）、`manual_review_check`（检查/匹配项数与不一致数）。
- `review_queue`：
  - `non_evaluable_categories`：`{batch_id, order, category_index, category, support_count, reason}`；
  - `tiny_or_nonfinite_weight_batches`：极小权重和、非有限权重和、零权重和批次及 `reason`、`weight_sum`；
  - `constant_probability_batches`：恒定概率批次（`discrimination="indistinguishable"`）；
  - `extreme_probability_batches`：含精确 0/1 记录的批次及条数；
  - `merge_violations`：边界关系不成立的类别对及界值。
- `classification`：`usable`、`review`、`undeterminable` 三个批次 ID 列表，互不相交且并集等于全部输入批次。
- `batches[]`：每批包含全部计数字段、`probability_constant`、`discrimination`、`weight_scale_applied`、`weight_sum`（不可判时为 `null`）、`weight_sum_finite`、`batch_evaluable`、`status`、`reasons`、可选 `error`、`brier_score`/`quality_score`（不可判为 `null`）、`categories_detail[]`（不可评估类别数值为 `null` 并附 `reason`）、`merges[]`（每对的类条件分、加权下界、`bound_available`、`within_bounds`、`violation`、直接合并 Brier/质量分与未合并索引）。

分类规则一览：

- `undeterminable`：输入结构非法（概率维度不符或含非有限值、标签越界），或权重和非有限/非正；不得直接用于修复决策。
- `review`：批次可评分，但存在不可评估类别、概率恒定、权重和小于 1e-6，或存在合并边界违规；需研究员复核或补采样。仅含极端概率记录而无上述情形的批次仍为 `usable`，但会出现在极端记录清单中供抽查。
- `usable`：全部类别 support≥2 且类正权重和为正、概率可分辨、权重和正常、合并边界关系成立。

## 最近一次验收关键数字

运行时间 2026-12-11，种子 `20261211`，报告文件 `runtime/acceptance-report.json`：

- 总结果：`ACCEPTANCE_PASS: 33 checks`，进程退出码 0；单元测试 178/178；全新 `build-verify` 目录 CTest 通过。
- 数据规模：300 批、461,694 条记录；每批记录数区间 [27, 3999]；类别数覆盖 6–12；含极端概率记录的批次 295 个。
- 对独立参考最大绝对偏差：评分 1.61e-15、质量分 8.33e-16、校准偏差 3.61e-16、区间端点 3.70e-16、类别 Brier 3.19e-16、合并评分 1.65e-15（业务阈值均为 1e-6）；300/300 批匹配，不一致批次 0。
- 手工复核：2,948 项批次状态/类别可评估性判定全部一致（`matched=2948`）。
- 重复与跨批计数闭合：有效样块 460,869 + 重复条目 825（825 条均为全载荷精确重复）= 461,694；跨批重复记录行 281,799、涉及不同 ID 281,313、全语料唯一 ID 179,556。
- 合并复核：10,996 个类别对，边界违规 0；原始数据独立重算最大误差 1.67e-15。
- 三分类闭合：`usable=87`、`review=211`、`undeterminable=2`（`B0031`、`B0186` 为整批零权重），三类之和 300；不可评估类别清单 246 项。
- 场景清单：极小权重批 6 个（`B0016`、`B0061`、`B0112`、`B0165`、`B0216`、`B0285`）；恒定概率批 8 个（`B0025`、`B0055`、`B0091`、`B0127`、`B0151`、`B0189`、`B0234`、`B0264`）；全零权重不可判批 2 个（`B0031`、`B0186`）。
- 权重缩放：9 档因子下评分相对未缩放最大差 6.00e-15（要求 ≤1e-9），校准区间两端最大差 1.28e-15（要求 ≤1e-6）；因子 1 重复运行评分差为 0。
- 方向与漂移：第 200–300 批共 100 个相邻对，变化方向与独立真实参照一致 100/100（参照相邻变化最小绝对值 2.99e-3）；后 100 批评分误差斜率 4.38e-19/批、累计误差最大 2.00e-15、单点最大误差 7.77e-16，无单向累计偏移。
- 资源：基线完整评估子进程墙钟 4.84 s、峰值常驻 RSS 94.5 MiB，同时满足「≤8 s 且 ≤180 MiB」与「≤5 s 且 ≤300 MiB」两档；基线加 9 次缩放共 10 次完整运行的最大墙钟 5.19 s、最大峰值 RSS 106.8 MiB，每次均至少满足第一档（个别缩放运行墙钟略超 5 s，但远低于 8 s/180 MiB）。验收脚本总耗时约 92 s（含语料生成约 16 s、独立参考约 14 s、构建与全部子进程）。

资源数字为该次共享主机上的子进程墙钟与 `ru_maxrss`，会随机器负载小幅波动；验收对每次运行分别断言两档组合之一，且不允许通过跳过批次或丢弃异常记录满足指标。

## 接入真实评估记录

当前交付环境中未发现平台下发的真实数据包，因此仓库以同构确定性语料完成全部验证；生成器刻意把题面列举的每一种不规则形态按固定种子注入，确保验收可重复。平台或研究员拿到真实目录后无需修改代码：

```bash
cmake --build build -j
./build/pigment_eval \
  --input /path/to/real-batches-dir \
  --output /path/to/result.json \
  --reference /path/to/independent-reference.json \
  --manual-reviews /path/to/manual_reviews.json
```

真实目录中每个批次可为一个 JSON/JSONL 文件或任意受支持布局，字段遵循上文契约或使用别名；若独立依据与手工复核的文件名/位置不同于默认探测，显式传入对应路径；不需要比对时加 `--no-reference --no-manual-review`。退出码 0 表示参考与手工比对全部一致；`result.json` 的 `summary.reference_check`、`summary.manual_review_check` 与 `review_queue` 可直接用于安排补采样块。

## 实现说明

- 数值累加使用 `long double`，JSON 输出按 20 位有效数字序列化，46 万条规模下与独立 Python `float` 参考的偏差保持在 1e-15 量级。
- 内存按「单批文件文本与 DOM → 单批结果 → 全局样块 ID 集合 → 最终结果向量」组织；原始记录不跨批驻留，峰值 RSS 远低于 180 MiB 上限。
- 评估覆盖全部批次与全部记录：不跳过批次、不忽略零权重行、不丢弃极端概率记录；零权重行仍计入计数与类别支持数。
- 本仓库不包含 git 提交动作；`tools/acceptance.py` 会在 `runtime/acceptance/` 内重建语料与结果，该目录仅为可再生产物。
