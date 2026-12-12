# 匣钵牌号判别复核内核（kb_review）

单进程 C++17 复核内核。读入整季匣钵装料记录与在产名册，按「窑车工位 × 装料牌号」
组合去重归组，输出逐组合与全区的判别改善量中心估计、名义 90% 置信区间、专门状态、
相邻组合差异裁决、需补样清单与权重结构摘要；可另附实验室独立核定清单做容差比对。

## 1. 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：
- `build/kb_review`：复核内核 CLI
- `build/kb_gen`：合成季末数据与核定清单（含全部非常规情形）
- `build/kb_tests`：22 个 GoogleTest 用例

## 2. 输入文本格式

匣钵记录（`|` 或制表符/逗号分列，`#` 为注释，首行表头）：

```
station|grade|load_kg|batch|saggar_id|hc|unit
W001|G01|22.5|B03|S000127|1706.5|Oe
W001|G01|22.5|R02|S000127|1358.2|kA/m
```

- `saggar_id` 为匣钵唯一编号；同一只匣钵复检跨批次复用同一编号，内核按首次出现计一次。
- `unit` 取 `kA/m` 或 `Oe`，统一按 `kA/m = Oe / (4π/10)` 归一化（1 kA/m ≈ 1.256637 Oe）。

在产名册（本季在产的工位×牌号全集，整轮缺样组合也必须在册）：

```
station|grade
W001|G01
```

核定清单（实验室独立核定，分 `GLOBAL/COMBO/PAIR` 三节）：见 `data/season_lab.txt`。

## 3. 复核口径

- 有效匣钵：按 `saggar_id` 去重后的匣钵，读数固定落在其登记组合，复检行不跨组迁移。
- 中心估计：有效读数（kA/m）的样本均值；全区为全部有效匣钵的合并均值，不丢记录。
- 名义 90% 区间：`mean ± t_{0.95}(n-1) · s/√n`，t 临界值由逆正则化贝塔精确求解。
- 专门状态（不可引用，不给中心量/区间）：
  - `SINGLE_SAGGAR`：仅 1 只有效匣钵，原因 `ONLY_ONE_EFFECTIVE_SAGGAR`；
  - `ZERO_SPREAD`：读数完全一致（相对方差 < 1e-24），原因
    `ALL_COERCIVITY_READINGS_IDENTICAL`；
  - `NO_SAMPLE`：整轮无送样，原因 `NO_SAGGER_SAMPLED_DURING_WHOLE_CAMPAIGN`。
- 相邻差异：名册排序后相邻两组合，双方均可引用且 90% 区间不相交才判 `distinguishable=1`。
- 宽度上限：有效匣钵占全区 < 0.5% 的可引用组合，区间宽度不得超过全区宽度 3 倍。
- 权重占比：`组合有效匣钵数 / 全区有效匣钵总数`。

## 4. 运行

```bash
# 仅复核
./build/kb_review records.txt roster.txt report.txt
# 复核并与核定清单比对（退出码 0 表示全部容差通过）
./build/kb_review records.txt roster.txt report.txt lab.txt
# 生成 5000 条 / 350 组合的季末数据
./build/kb_gen rec.txt roster.txt lab.txt 5000 350 20261212
```

标准输出给出组合数、可引用/不可引用数、全区有效匣钵数、耗时，以及（附清单时）
中心偏差、匣钵数、状态、相邻差异、宽度上限六类失配计数，全 0 且 `all_ok=1` 即通过。

## 5. 需求对照

| 业务要求 | 实现与验证位置 |
| --- | --- |
| 1 中心偏差≤2%、有效匣钵数完全相等 | `engine.cpp checkAgainstLab`，`test_acceptance.cpp` |
| 2 复检去重不串组、口径不丢记录 | `engine.cpp runReview` 去重归组，`test_engine.cpp` |
| 3 三类专门状态、可引用+不可引用=总数 | `stats.hpp ComboStatus`，`test_engine.cpp` |
| 4 90% 区间覆盖率 88–96%、宽度中位数 | `test_invariants.cpp` 蒙特卡洛、`test_acceptance.cpp` |
| 5 单位归一化、整体缩放裁决不变 | `stats.cpp toKAm`，`test_invariants.cpp` |
| 6 端到端耗时/内存 | 5000×350 实测约 0.02 s、约 6 MiB（限额 25 s/320 MiB） |
| 7 相邻差异一致、小占比宽度≤3 倍 | `engine.cpp` 配对与宽度审计，`test_engine/acceptance` |
| 8 补样清单条目数=不可引用数、增量隔离 | `report.cpp RESAMPLE`，`test_engine.cpp` |
