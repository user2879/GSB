# 声学片段留存链路 `acoustic_archive`

面向产线声学监测的可长期留存复核样本组件：按到达顺序处理本地片段元数据流，
在 **4000 段**容量内输出留存集合与按设备/时间窗的取回结果，并产出状态时长构成、
异常覆盖、30 分钟窗口取回率、8 时段覆盖、长期漂移、单段处理耗时与进程峰值 RSS
等可复核指标。C++17 + CMake，单进程，仅依赖 POSIX/Linux 接口（`/proc`、
`getrusage`），无需网络、数据库或第三方库。

业务口径中的“产线全量归档占比”由独立文件 `archive.txt` 给出，组件只读取对照，
不自行生成该口径。

---

## 1. 一键构建与验收

```bash
# 构建（WSL Ubuntu / g++ / cmake）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# 单元测试 + CTest
./build/acoustic_tests
ctest --test-dir build --output-on-failure

# 一键：构建 + 测试 + 2万/30万 × 种子11/2024 独立验收矩阵
scripts/run_checks.sh
```

`scripts/run_checks.sh` 支持环境变量覆盖：

```bash
ACCEPT_SEEDS=11 ACCEPT_LENGTHS=20000 scripts/run_checks.sh   # 快速冒烟
SKIP_ACCEPTANCE=1 scripts/run_checks.sh                     # 只构建+测试
```

独立验收器 `tools/acceptance.py` 只用 Python 标准库，**不信任 `metrics.json`
的结论**：它重新解析原始流、`archive.txt`、`manifest.json`、`retention.tsv`
与 `decisions.tsv`，自行重算全部业务闸门，并真实调用 `query` 子命令。
矩阵报告写入 `work/acceptance/acceptance-report.json`，每个用例另有
`work/acceptance/runs/<case>/verification.json`。

---

## 2. 快速运行

仓库自带一个贴近题面分布的可复现数据生成器（长空载簇、换型/密集切换簇、
稀疏异常冲击、每设备 30 分钟 burst、96 行六类边界数据）：

```bash
python3 tools/generate_dataset.py --length 20000  --seed 11 --out /tmp/ac-data-20k-v2 --edge-count 96
python3 tools/generate_dataset.py --length 300000 --seed 11 --out /tmp/ac-data-300k  --edge-count 96

./build/acoustic_archive run \
  --segments /tmp/ac-data-20k-v2/segments.txt \
  --archive  /tmp/ac-data-20k-v2/archive.txt \
  --out      work/demo-20k \
  --queries  /tmp/ac-data-20k-v2/queries.txt \
  --capacity 4000
```

查询留存集合（需求 6）：

```bash
./build/acoustic_archive query \
  --retention work/demo-20k/retention.tsv \
  --device DEV-IMP-00 \
  --start 1767229695.229 \
  --end   1767231495.229

# 空窗口：只输出表头，退出码 0，不报错
./build/acoustic_archive query --retention work/demo-20k/retention.tsv \
  --device DEV-NO-SUCH --start 0 --end 100
```

时间参数支持 Unix 秒 / 毫秒 / 微秒（按数量级自动识别）以及
`YYYY-MM-DD HH:MM:SS[.fff]`（按 UTC 解释）。`--start/--end` 也可传带
`T` 或 `Z` 的 ISO 时间。

退出码：`0` 成功；`1` 输入/运行错误；`2` 参数错误；`3` 仅在 `run --strict`
且组件综合验收未通过时返回。

---

## 3. 输入格式

### 3.1 片段元数据 `segments.txt`

每行一段，按进入时刻排列，空白分隔（若行内含逗号则按逗号切分）：

```text
SEG-0000001 DEV-BG-02 空载 512.375 1767225600.123
SEG-0000002 DEV-IMP-00 异常冲击 1.204 1767229600.000
```

字段顺序：`片段编号 设备编号 运转状态标注 片段时长 进入时刻`。

- 时长可省略（4 字段时第 4 列解释为进入时刻），空值 / `NA` / `缺失` 视为
  缺失时长（按 0 参与时长统计并打 `W_DURATION_MISSING`）。
- 时长支持纯数字（秒）与后缀 `ms/us/µs/min/s` 及中文
  `毫秒/微秒/分钟/秒`，统一归一到秒。
- 时长为 `0` 记 `W_DURATION_ZERO`；进入时刻早于已处理最大时刻记
  `W_OUT_OF_ORDER_TIME`（仍继续处理）。
- 重复片段编号：第一次出现生效，后续行记 `D_DUPLICATE_ID` 并跳过。
- 状态不在 `archive.txt` 已知集合内：记 `E_UNKNOWN_STATE` 并排除，不中断。
- 列数不足 / 时间不可解析 / 编号设备状态为空：记 `E_MALFORMED_LINE` 跳过。
- 可选表头（含 `segment_id` / `片段编号` / 首字段 `id` 等）记 `I_HEADER`。

### 3.2 全量归档口径 `archive.txt`

独立业务文件，每行 `状态名 时长占比`，占比可为小数（`0.87`）或百分数
（`87`），支持逗号/空白分隔与简单表头；读取后归一化。例如：

```text
空载 0.879939
换型 0.019687
密集切换 0.001332
正常运转 0.099042
异常冲击 0.0000003
```

异常状态按关键词自动识别：`异常/冲击/故障/报警/告警` 或
`anomal/impact/shock/fault/alarm`（大小写不敏感）；也可用
`--anomaly-state <状态名>` 重复指定。

### 3.3 查询文件（可选）

每行 `设备,开始时间,结束时间`（逗号或空白分隔），通过 `--queries` 传入；
组件还会为每个异常事件自动追加其 `[t, t+1800s]` 窗口查询。

---

## 4. CLI 参考

`acoustic_archive run` 主要选项：

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `--segments` / `--input` | 必填 | 片段元数据路径 |
| `--archive` / `--reference` | 必填 | 独立全量状态占比文件 |
| `--out` | `acoustic-output` | 产物目录（自动创建 `queries/`） |
| `--capacity` | `4000` | 留存容量上限 |
| `--window-seconds` | `1800` | 异常后取回窗口长度（秒） |
| `--bins` | `8` | 按物理到达行等分的时段数 |
| `--duration-classes` | `12` | 全局时长分位层数 |
| `--duration-unit` | `auto` | 强制时长单位 `auto/s/ms/us/min` |
| `--anomaly-state` | 自动 | 显式异常状态名，可重复 |
| `--queries` | 无 | 批量查询文件 |
| `--query "设备 起 止"` | 无 | 单次查询，可重复 |
| `--strict` | 关 | 综合验收失败时退出码 3 |

`acoustic_archive query`：`--retention retention.tsv --device D --start T
--end T [--output FILE]`；结果按 `(进入时刻, 物理行号)` 排序。

---

## 5. 输出产物（`--out` 目录）

| 文件 | 内容 |
| --- | --- |
| `retention.tsv` | **留存集合本身**（交付主结果）：`segment_id device_id state duration_seconds entry_time_seconds line_no`，按物理行号排序 |
| `retention.txt` | 留存片段的原始五字段文本（保留原始时长/时间词法） |
| `decisions.tsv` | 每个物理输入行一行：行号、原字段、处置码、动作、标记 |
| `composition.csv` | 各状态的归档占比 / 全量占比 / 留存占比 / 绝对偏差 / 时长与段数 |
| `periods.csv` | 8 个到达时段的全量与留存构成、逐状态偏差、异常段数 |
| `drift.csv` | 约 1000 个等间隔 checkpoint 的逐状态漂移 |
| `drift_trace.tsv` | **每个有效时刻**一行：时刻、物理行、最大偏差、是否处于异常窗口、各状态留存时长占比；供独立精确复核需求 3 |
| `anomaly.csv` | 逐异常设备汇总与逐事件 30 分钟窗口的分母/取回数/比例 |
| `query_results.tsv` | 全部查询的命中明细（含 `hit_count`） |
| `queries/query_XXXX.tsv` | 每个查询各自的结果文件 |
| `metrics.json` | 全部计数、指标、P95/P99/峰值 RSS、各需求开关与 `checks.overall_pass` |
| `run_report.txt` | 工程师可读的运行摘要 |

---

## 6. 算法与口径

组件对输入做四遍顺序扫描（本地磁盘、单进程），不把 2 万–30 万行全部解析成
长生命周期对象：

1. **首遍扫描**：逐行解析与按 ID 去重，统计各状态段数/时长、收集全部时长
   样本（用于 12 个全局时长分位边界）、按设备收集异常冲击事件。
2. **分层统计扫描**：物理行号等分 8 个到达时段
   `bin = min(7, (line-1)*8 / totalLines)`（`totalLines` 为文件物理行数，
   与题面“按进入时刻等分”的到达顺序一致；追加的异常批边界行也按其物理位置
   归属）。建立三类层：
   - `A:<设备>`：异常冲击段，**全部保留**（保证需求 2 的 90% 覆盖，实际 100%）。
   - `W:<上下文>:<合并簇>`：异常设备在冲击后 30 分钟内的片段；同设备重叠
     窗口合并为簇，默认配额 `ceil(90%)`，容量紧张时回退 `ceil(85%)`。
   - `O:<状态>:<时段>:<时长分位层>`：普通层；每个非空层至少 1 槽，剩余名额
     用贪心逐槽最小化“相对 `archive.txt` 的 3pp 偏差 + 相对 8 时段全量口径
     的 6pp 偏差”的归一化平方损失。
3. **在线选择扫描**：每个层一个 `DurationBalancedReservoir`，名额固定为
   配额，目标时长和为 `配额 × 层平均时长`；新段到达时仅在替换能使层实际
   时长和更接近目标时，按“最接近理想替换时长”的槽位一对一替换。这样保证
   每层最终段数固定且**时长构成**贴近配额预期，而不是按段数均匀。同一遍中
   记录每段处理耗时样本，并对每个有效到达前缀计算留存样本 vs 该时刻全量
   前缀的逐状态时长偏差，输出精确超限计数、超限速率、异常窗口子集统计与
   逐时刻轨迹。
4. **处置码扫描**：重放解析/去重，为每个物理行写业务处置结果，并把最终
   留存 ID 集合与动作集合对齐。

资源控制：片段编号去重使用内置的精确紧凑去重器 `IdDedup`——开放寻址
哈希表保存 FNV 指纹与分块竞技场句柄，ID 字节存入 1 MiB 分块竞技场，
指纹命中后再做逐字节比较，因此哈希碰撞不会合并不同 ID，且内存与编号
长度基本解耦（不存在 `unordered_set<string>` 每节点的字符串对象开销）；
各遍扫描之间 `clear()` 仅清空表并回绕竞技场、复用已分配块。耗时样本
向量在 RSS 读取前释放；`drift_trace.tsv` 以缓冲流在**计时区外**写入
（不把文件 IO 计入 P95，也不在内存缓存轨迹）；峰值 RSS 在所有处理
结束后读取 `/proc/self/status` 的 `VmHWM` 与
`getrusage(RUSAGE_SELF).ru_maxrss` 取大值。独立验收另用
`/usr/bin/time -v` 的 `ru_maxrss` 交叉测量。

需求 4 的两档组合在 `metrics.json` 中分别判定：

- A 档：`P95 ≤ 40 µs` 且 `峰值 RSS ≤ 65536 KB` 且第 1 项最大偏差 `≤ 3 pp`；
- B 档：`40 ≤ P95 ≤ 60 µs` 且 `峰值 RSS ≤ 49152 KB` 且偏差 `≤ 4 pp`。

需求 2/3/5/6 的闸门在两档下保持同一严格口径。

---

## 7. 独立验收结果（seed 11 与 seed 2024，边界 96 行）

以下数字由 `tools/acceptance.py all` 独立重算得到（机器为 16 核 WSL，
验收时另有并行任务，P95 仍有数量级余量）：

| 用例 | 留存 | 第1项最大偏差 | 异常覆盖 | 最小单事件窗口取回率 | 漂移超限时刻占比 | 异常窗口漂移超限 | 8时段最大偏差 | 异常时段 | P95 | 外部峰值 RSS | 结论 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 20000 / seed11 | 4000 | 0.8615 pp | 8/8 | 0.9020 | 0.00% (0/20048) | 0 | 1.6859 pp | 8/8 | 4.17 µs | 17068 KB | 13/13 检查通过 |
| 20000 / seed2024 | 4000 | 0.6251 pp | 8/8 | 0.9016 | 0.00% | 0 | 1.7432 pp | 8/8 | 5.01 µs | 17264 KB | 13/13 |
| 300000 / seed11 | 4000 | 0.5972 pp | 10/10 | 0.9041 | 0.9945% (2984/300048) | 0 | 3.5660 pp | 8/8 | 4.60 µs | 24744 KB | 13/13 |
| 300000 / seed2024 | 4000 | 0.6540 pp | 10/10 | 0.9024 | 0.2946% | 0 | 2.5852 pp | 8/8 | 4.65 µs | 24920 KB | 13/13 |

全部用例均满足：

- 需求 1：每个状态偏差均 `≤ 3 pp`（远优于界限；A 档资源组合成立）。
- 需求 2：每台异常设备异常段覆盖率 100%（≥90%）；**每个**异常事件的
  30 分钟窗口取回率与每设备合并比例均 `≥ 85%`（实测最低约 0.902，
  与 `ceil(0.9n)` 配额设计一致）。
- 需求 3：逐时刻轨迹独立复算，超限占比 `≤ 5%`；异常窗口内超限为 0。
  seed2024/300k 存在少量瞬时偏差峰值（最大 13.04 pp）但仅 0.295% 时刻
  越界，符合题面“比例”口径。
- 需求 4：P95 ≈ 4–9 µs（随主机负载波动，仍远低于 40 µs）；最终紧凑
  去重下 30 万段外部峰值 RSS ≈ 24 MiB（< 64 MiB，也 < 48 MiB 的 B 档
  内存线），A 档成立。另做过极端编号压力：把 30 万行的片段编号全部
  映射为 64 字符长 ID（重复行映射保持一致），外部峰值 RSS 约 41 MiB，
  业务指标与短 ID 完全一致，仍满足 64 MiB 硬线。
- 需求 5：异常冲击出现在全部 8 个时段且留存中 8/8 时段可见；每时段每状态
  偏差 `≤ 6 pp`（最高 3.57 pp）。
- 需求 6：对全部异常事件逐一调用 `query` CLI，返回 ID 与顺序和独立过滤
  排序完全一致；空窗口仅表头、退出码 0；`query_results.tsv` 全部分组
  核对一致。
- 需求 8：`decisions.tsv` 行数等于输入物理行数，逐行处置码与独立回放
  完全一致，六类边界码各 16 行（生成器场景）均存在，留存动作集合与
  `retention.tsv` 完全相等。

复现：

```bash
python3 tools/generate_dataset.py --length 300000 --seed 2024 --out /tmp/ac-data-300k-s2024
python3 tools/acceptance.py verify-one \
  --dataset /tmp/ac-data-300k-s2024 --run work/acceptance/runs/n300000-s2024
```

> 说明：`tools/generate_dataset.py` 是在没有真实输入时提供的**数据替身**，
> 其分布（状态时长区间、簇结构、异常位置、边界行）按题面描述构造；组件本身
> 只依赖第 3 节的文本格式，不绑定生成器的 ID 或种子。

---

## 8. 处置业务码

| 码 | 含义 | 动作 |
| --- | --- | --- |
| `I_HEADER` | 表头行 | 忽略 |
| `E_MALFORMED_LINE` | 字段不足/时间不可解析/关键字段为空 | 跳过该行 |
| `D_DUPLICATE_ID` | 片段编号重复（首次已生效） | 跳过重复 |
| `E_UNKNOWN_STATE` | 状态不在 `archive.txt` 已知集合 | 排除该段 |
| `W_DURATION_MISSING` | 时长缺失/`NA`/空 | 按 0 参与，标记 `MISSING_DURATION` |
| `W_DURATION_ZERO` | 时长为 0 | 标记 `ZERO_DURATION` |
| `W_OUT_OF_ORDER_TIME` | 进入时刻早于已处理最大时刻 | 保留处理，标记 `OUT_OF_ORDER_TIME` |
| `OK_RETAIN` | 正常段且进入留存集合 | `RETAIN_IN_SAMPLE` |
| `OK_NOT_SELECTED` | 正常段但未中选 | `NOT_RETAINED` |

边界段若被留存，动作记为 `RETAIN_BOUNDARY_RECORD`；未留存记
`BOUNDARY_NOT_RETAINED`。码的优先级为：缺失时长 > 零时长 > 乱序时间 >
普通中选/未中选（与逐段解析顺序一致）。

---

## 9. 目录结构与测试

```text
CMakeLists.txt              构建 acoustic_core 静态库、acoustic_archive、acoustic_tests
include/acoustic/            common / parse / record / engine 头文件
src/common.cpp               切词、有限数解析、FNV、数字/时间格式化
src/parse.cpp                片段时长/时间、archive、异常状态识别
src/engine.cpp               四遍扫描、分层配额、时长均衡蓄水池、漂移、产物
src/report.cpp               metrics.json
src/main.cpp                 run / query CLI
tests/test_core.cpp          解析、查询排序/空结果、最小端到端流水线（CTest）
tools/generate_dataset.py    可复现数据集 + 独立 archive + queries + manifest + 边界行
tools/acceptance.py           独立验收器（矩阵编排 + 13 项检查 + 报告）
scripts/run_checks.sh         一键构建/测试/验收
```

单元测试覆盖：多格式时长与时间解析、archive 归一化、异常关键词、查询窗口
排序与空结果、去重/未知状态/畸形行计数与最小流水线。运行：

```bash
cmake --build build -j && ./build/acoustic_tests && ctest --test-dir build
```

---

## 10. 环境与边界假设

- Linux/WSL Ubuntu，g++（C++17）与 CMake ≥ 3.16；构建选项
  `-Wall -Wextra -Wpedantic -O2 -DNDEBUG`，无警告。
- 单进程、本地磁盘文件；30 万段短编号实测峰值 RSS 约 24 MiB，
  64 字符长编号压力变体约 41 MiB，均低于 64 MiB 上限。
- 输入为 UTF-8 串行文本；状态集合以 `archive.txt` 为准，因此新增状态标注
  无需改代码（异常识别可由 `--anomaly-state` 显式指定）。
- 8 时段按**物理到达行号**等长划分（题面“按进入时刻等分”在文件已按进入
  时刻排列的前提下等价于顺序等分）；30 分钟窗口默认 1800 秒，可用
  `--window-seconds` 调整，验收器用 `--window-seconds` 同步。
