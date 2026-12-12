# GSB 骨骼绑定批处理重投影内核

面向解剖教学平台的确定性批处理稀疏矩阵 × 稠密向量内核（C++17 + OpenMP +
CMake）。输入为本地 CSR 稀疏矩阵与 8–64 个批向量，输出逐行逐元素投影、
权重集中度分类与退化顶点标记。

## 构建

```bash
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build-rel -j
ctest --test-dir build-rel --output-on-failure
```

AVX2/FMA 由 CMake 自动探测；不支持时回退到可移植标量实现。

## 命令行

```bash
# 生成语料（矩阵 + 批向量 + 静态导出参考），--skewed 生成长行偏斜矩阵
gsb gen --rows 800000 --cols 192 --K 8 [--skewed] [--f32] \
    matrix.gsbm batch.gsbv ref.gsbr

# 整批内核（输出 .gsbo）
gsb run --threads 16 matrix.gsbm batch.gsbv out.gsbo

# 对照参考做绝对/相对误差、分类与退化复核
gsb verify matrix.gsbm batch.gsbv ref.gsbr out.gsbo

# 不同线程数 + 相邻子批重提交的逐位一致性
gsb determinism matrix.gsbm batch.gsbv

# 稳态吞吐 / 延迟 / 峰值 RSS
gsb bench --threads 16 --warmups 2 --iters 5 matrix.gsbm batch.gsbv

# 内存有界的流式分块路径（K 较大时使用）
gsb run-stream --threads 16 --tile-k 8 matrix.gsbm batch.gsbv out.gsbs
gsb verify-stream matrix.gsbm batch.gsbv ref.gsbr out.gsbs
```

## 一键验收

```bash
./tests/acceptance.sh
```

脚本覆盖：单元测试、逐元素误差（绝对 1e-9 + 相对 1e-12 混合口径）、
线程/子批确定性、分类与退化正确性、一档吞吐与 RSS、K=8/64 延迟与增长
倍率、流式路径以及偏斜矩阵吞吐下降界限。

## 业务要求映射

| 要求 | 实现位置 |
| --- | --- |
| 1 数值精度 | `src/kernel.cpp` 双精度固定顺序累加；`src/verifier.cpp` 混合口径 |
| 2 吞吐/内存 | `src/partition.cpp` 均衡分区；`src/memory.hpp` RSS；流式路径 |
| 3 偏斜 ≤25% | LPT 静态分区 + 行级并行；`tests/acceptance.sh` 偏斜比检查 |
| 4 完全一致 | 固定操作顺序、无动态调度；`gsb determinism` |
| 5 延迟/增长 | `gsb bench`、流式分块；验收脚本断言 |
| 6 读入 ≤1.2x | 骨骼主序 + 单次顺序扫描；`read_to_matrix_ratio` 指标 |
| 7 两类分类 | `classify_row` 与流式预处理，分类只依赖行权重 |
| 8 退化标记 | 全零/单非零分析 + 骨骼隶属位图，去重排序输出 |

设计细节见 `docs/DESIGN.md`，二进制格式见 `include/gsb/types.hpp`。
