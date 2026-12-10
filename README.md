# 桥梁工况网格批量换算内核

`bridge-kernel` 在单进程内连续处理桥梁监测批次，对每个查询点按温度、车流量和结构龄期执行三维网格换算，并与单点高精度参考系数比对。实现目标是同时满足两级误差界限、批级时延分位、稳态/峰值内存、边界点数值合规和规模配置校验，不以跳过批次或丢弃边界点换性能。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

项目使用 C++17 和 CMake；单元测试使用 GoogleTest（若系统未安装，测试目标会自动跳过）。可选 ASan/UBSan 构建：

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -O1'
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
```

## 运行

```bash
./build/bridge-kernel \
  --grid GRID.csv \
  --queries QUERIES.csv \
  --reference REFERENCE.csv \
  --config CONFIG.json \
  --output-dir OUT
```

也可用位置参数：`bridge-kernel GRID QUERIES [REFERENCE] [CONFIG] [OUT]`。未提供 `--reference` 时仍会换算，但无法完成精度验收，`summary.json` 的总状态将为 `FAIL`。

常用选项：

- `--threads N`：批内解析/换算线程数，默认取硬件线程并上限为 16。
- `--overlimit-cap N`：每批保留的最大超限记录数，默认 4096。
- `--tight X`、`--loose X`、`--tight-ratio X`：默认分别为 `1e-6`、`1e-3`、`0.999`。
- `--p95-ms X`、`--rss-mib X`：覆盖配置中的时延与 Tier-A 内存目标。
- `--default-scope`：未给配置文件时启用题面规模范围。
- `--no-strict-accuracy`：精度失败时也返回 0，仍写入失败统计。
- `--quiet`：不输出终端摘要。

## 输入格式

### 工况网格

推荐长表 CSV，每行一个网格节点：

```csv
temperature,traffic,age,coefficient
4.0,0.0,0.0,0.8012
4.0,0.0,1.0,0.7955
```

三轴节点必须严格递增，且每个 `(temperature,traffic,age)` 组合恰好出现一次。列名支持中英文别名和常见的 `temp/flow/structure_age/factor` 等写法。

`.json` 网格支持三轴节点数组和扁平或嵌套系数；扁平系数按 `[temperature][traffic][age]` 存储，嵌套数组同时接受该顺序及反向 `[age][traffic][temperature]`。

### 查询批次

推荐 CSV：

```csv
batch,point_index,temperature,traffic,age
B001,0,24.5,830,7.2
B001,1,25.0,840,7.2
```

也支持无批次列、无点位号列、无表头及 TSV 等变体。查询路径可以是单个文件，也可以是目录；目录内文件按文件名排序，每个文件可包含一个或多个连续批次。若查询自带参考列，也可以省略外部 `--reference`。

### 参考系数

外部参考文件支持 `batch,point_index,reference` 形式，也支持只有一列的全量参考；单列文件会按查询批次点数顺序自动切分。参考值为 `na`/空值时视为该点不可比。每个可比点都参与误差统计。

### 业务配置

JSON 示例：

```json
{
  "temperature_nodes": [16, 64],
  "traffic_nodes": [12, 48],
  "age_nodes": [8, 32],
  "batch_points": [50000, 500000],
  "batch_count": [8, 20],
  "overlimit_cap": 4096,
  "tight_tolerance": 1e-6,
  "loose_tolerance": 1e-3,
  "tight_ratio": 0.999,
  "p95_limit_ms": 180,
  "rss_tier_a_mib": 200,
  "rss_tier_b_mib": 340,
  "max_increment_mib": 64
}
```

规模范围可使用 `[min,max]` 或 `{"min":...,"max":...}`。网格轴点数、批次数或任一批点数越界时返回 `E_SCOPE`，消息携带 `axis=... value=... allowed=...`，不会按部分规模静默换算。

## 输出

`--output-dir` 下生成：

- `coefficients.csv`：逐点批次、点位、换算系数和状态；状态为 `OK` 或 `OUT_OF_RANGE` 等明确标记。
- `batch_summary.csv`：每批点数、越界数、可比点数、两级误差计数/比例、最大/平均误差、超限总数及保留数、批次耗时。
- `overlimits.csv`：超过紧容差的点，按绝对误差降序保留至每批上限；包含批次序号、点位号、三轴坐标、换算系数、参考值和误差。
- `summary.json`：总 `PASS/FAIL`、精度/边界/时延/增量/资源组合分项，以及资源实测和每批统计。

## 数值语义

- 网格内部及节点上执行严格三线性插值；坐标恰好等于角点或内部节点面时精确命中节点值。
- 坐标位于最外沿外、且距该轴端点不超过一个局部轴步长时，沿边界单元做线性外推，结果仍为有限数值并纳入精度比对。
- 超出端点一个局部轴步长以上时返回 `OUT_OF_RANGE`，结果 CSV 不写数值系数，避免沉默的错误数值。
- 非有限坐标返回 `INVALID_INPUT`；插值溢出返回 `NON_FINITE_RESULT`。
- 同一输入在不同线程数或不同批次切分下，逐点换算系数保持不变。

## 性能与内存设计

批次文件通过只读 `mmap` 流式访问，并用 4096 行检查点并行切分；解析缓冲、查询/参考点数组和每线程输出缓冲跨批复用。每批在结束时刷写结果，避免跨批无界缓存。超限清单使用固定容量堆，只淘汰误差较小的条目，不做整批丢弃。

判定口径：

- 精度：每批均满足 `<=1e-6` 比例不低于配置值，且所有可比点 `<=1e-3`；参考缺失会使精度检查失败。
- 时延：P95 不超过目标，且最慢批不超过 P95 的 2.5 倍。
- 内存：可解释增量不超过 `max_increment_mib`（默认 64 MiB）。
- 资源组合：Tier-A 为 P95 `<=180 ms` 且峰值/稳态 RSS `<=200 MiB`；Tier-B 为 P95 `<=90 ms` 且峰值/稳态 RSS `<=340 MiB`。两档都不放宽精度和边界要求。

## 独立验收

仓库附带夹具生成器和独立 Python 验收脚本：

```bash
python3 tools/generate_fixture.py \
  --out-dir work/stress --temperature-nodes 64 --traffic-nodes 48 \
  --age-nodes 32 --batches 8 --points 500000

./build/bridge-kernel \
  --grid work/stress/grid.csv --queries work/stress/queries.csv \
  --reference work/stress/reference.csv --config work/stress/config.json \
  --output-dir work/stress/out

python3 tools/acceptance.py \
  --grid work/stress/grid.csv --queries work/stress/queries.csv \
  --reference work/stress/reference.csv --config work/stress/config.json \
  --output-dir work/stress/out
```

`tools/generate_fixture.py` 内含独立标量插值参考实现；`tools/acceptance.py` 独立比对输出系数、边界状态、两级误差、超限清单上限和两档资源组合。
