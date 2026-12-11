# bitplane — 定宽位编码记录 → 位平面 / 位字段序列转换组件

面向互动解谜题库校验服务的单机 C++17 组件：读取批次描述与按记录连续
存放的编码字数组，产出校验器读取的目标位平面、聚集位字段序列、逐记录
状态与批级布局构成摘要，并保留按记录序号随机取回的能力。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

依赖：C++17 编译器、CMake、GoogleTest（`find_package(GTest)`）。

## 工具

- `build/bpc_cli <descriptor> <encoded.bin> <planes.bin> <gathered.bin>
  <status.bin> <summary.json>`：端到端转换；存在被拒绝记录时退出码为 1，
  描述符等致命错误退出码为 3。
- `build/bpc_bench <mixed|sparse> <record_count> <workdir>`：自带数据
  生成与 oracle 校验的基准工具，输出端到端耗时、吞吐、峰值 RSS、
  每记录平均字节数与位一致性结论。

## 库接口（`include/bitplane/`）

- `descriptor.h`：`load_descriptor` / `serialize_descriptor`
- `convert.h`：`convert_batch`（一次性读入小文件、预分配输出缓冲、
  单遍扫描），`BatchResult` 提供 `plane_bit`、`field_value`、
  `field_bit_offset`、`active_layout`、`record_status` 随机取回接口
- `encoding.h`：帧打包/解包与确定性随机数据生成，供调用方与测试复用
- `types.h`：描述符、状态枚举、结果与计时结构

## 设计要点

- 位序映射以“规范传输位”为唯一中间表示：源位序只影响负载读取时的
  字节内移位，目标位序只影响平面编号，全零、全一、单 1 位字段等边界
  记录走同一条代码路径，不做任何跳过或填充退化。
- 输出缓冲按上界一次性分配（位平面 `plane_count * ceil(N/8)`、
  聚集位 `N*plane_count/8+1`、状态与逐记录元数据各 N 项），无每记录
  堆分配；20 万记录、76 位布局的实测峰值 RSS 约 12 MiB。
- 拒绝记录与正常记录分列：状态数组逐记录给出可辨识原因，拒绝记录的
  位平面保持全 0 且不进入聚集序列，记录序号连续、不吞并邻记录。
- 摘要只统计实际处理（OK）记录，拒绝计数与逐记录状态之和一致。

## 实测（本机 WSL Ubuntu，Release，200000 记录、76 位混合布局）

- 端到端耗时约 0.14 s（上限 1.6 s）；2000 记录约 2 ms（上限 60 ms）
- 峰值 RSS 约 12 MiB（上限 160 MiB），吞吐约 140 万记录/秒
  （160 MiB 档下限 12 万）
- 32 个 1 位字段的稀疏布局吞吐高于混合布局，每记录平均字节数更低，
  满足 60% 吞吐与 2 倍内存的相对约束

文件格式见 `docs_file_formats.md`。
