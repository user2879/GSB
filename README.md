# 区域网格场等值交点批处理内核

`contour_batch` 从本地批次目录读入单精度区域标量场、等值要求、单元行列号与单元编号表，按统一的单元归属规则抽取交点，输出逐等值要求 CSV 交点表及可读批摘要。批次可整体送入，也可按任意行列 tile 分块送入；两类输入的表格内容与计数完全一致。

## 构建

环境：Linux（WSL Ubuntu 22.04 验证）、C++17、CMake ≥ 3.16、POSIX 线程。参考/验收工具需要 Python 3 与 NumPy。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Release 构建启用 `-O3 -DNDEBUG -march=native -fno-math-errno`。内核本身不依赖 Python 或 GPU。

## 快速运行

```bash
# 生成 512x512、4 个等值要求的批次和独立期望表
python3 tools/generate_batch.py work/demo \
  --rows 512 --cols 512 --levels=-0.75,-0.25,0.25,0.75

# 批处理
build/contour_batch work/demo work/demo.out --threads 8

# 与独立期望表逐条比较
python3 tools/verify_batch.py work/demo work/demo.out
```

输出目录包含：

- `level_000.csv` … `level_NNN.csv`：逐等值要求的交点表。
- `batch_summary.json`、`batch_summary.txt`：网格规模、等值要求数、总交点数、分级计数、缺测单元数、耗时、吞吐与峰值 RSS。
- stdout 单行机器可读摘要（`--quiet` 可关闭）。

CSV 列为：

```text
level_index,level,x,y,cell_row,cell_col,cell_id,edge,direction,exact_corner
```

`(x,y)` 是规范化坐标：`x = col / (grid_cols - 1)`、`y = row / (grid_rows - 1)`。`edge` 为 `top/left/bottom/right/corner`，`direction` 为沿该边正向的升降标记（`+1` 上升、`-1` 下降），`exact_corner=1` 表示等值恰好过格点。格式细节见 `docs/FORMAT.md`。

## 一键验收

```bash
python3 tools/acceptance.py --runs 3
# 或
tools/run_acceptance.sh --runs 3
```

验收脚本会重新构建并检查：单元测试、精确过角点、整块同值、缺测单元、8 个等值要求、tile 分块与显式单元表不变性、2048×2048 性能与 RSS、1→8 等值要求耗时倍率。结果写入 `work/acceptance/acceptance-result.json`。

本机（AMD Ryzen 7 6800H，WSL Ubuntu，16 逻辑线程）最近一次完整验收：

- `2048×2048`、4 个等值要求：中位批耗时 **38.6 ms**，**1.09×10^8 cells/s**，峰值 RSS **57.0 MiB**。384 MiB 与 256 MiB 两档均通过。
- 等值要求从 1 增至 8：中位耗时 `27.9 ms → 44.5 ms`，倍率 **1.599×**，低于 3.2×。
- 所有验收批次与独立期望表的错配条数均为 **0**；tile/显式单元表变体的 CSV 表逐字节一致。

## 核心设计

- 标量场与单元编号表优先用只读 `mmap`，tile 输入在主存中组装；单元行/列表支持 row-major 与显式乱序映射。
- 工作线程按连续单元行条带并行；每个线程把各等值要求的 CSV 行写入独立的临时 part 文件。
- 主线程按行条带顺序拼接 part 为最终逐级交点表，因此并行度、tile 划分与列分块不改变交点顺序或归属。
- 每个网格边只属于一个规范单元；每个精确过角点事件只由右下侧规范单元产生，避免相邻单元重复记账。
- 含缺测哨兵值的单元整块跳过并只计一次缺测；不会静默丢批次，也不会中断整批。
- 内存上不保留全量交点数组，part 文件边算边落盘，峰值 RSS 与交点数近似无关。

算法与归属规则详见 `docs/ALGORITHM.md`，输入格式详见 `docs/FORMAT.md`。

## 目录

- `src/contour_core.*`：批次加载、tile 组装、规范边/角点扫描与缺测统计。
- `src/main.cpp`：并行调度、有序 part 输出、摘要、CLI。
- `tests/test_core.cpp`：跨边交点、精确角点去重、同值区、缺测单元与条带不变性测试。
- `tools/generate_batch.py`：批次生成器与独立 NumPy 期望表参考实现。
- `tools/verify_batch.py`：零差异、计数一致与重复交点校验器。
- `tools/acceptance.py`：题面第 2–8 条的一键端到端验收。
