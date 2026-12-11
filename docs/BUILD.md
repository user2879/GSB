# 构建与运行

## 构建

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## 运行

```
./build/rainfall_cli <输入文件> [--output 输出.csv] [--summary 摘要.txt]
```

- 输入格式见 `docs/INPUT_FORMAT.md`，示例见 `examples/sample_input.txt`。
- 未指定 `--output` 时估计流写到标准输出；未指定 `--summary` 时摘要写到标准错误。
- 输出 CSV 每行对应一条输入记录（含缺测，`status=MISS`），字段为
  `index,station,status,estimate,lower,upper,width,valid_count`。
- 摘要含稳定估计值、末段区间宽度、有效/缺测/钳制/丢弃计数与常驻内存。

## 测试

```
ctest --test-dir build --output-on-failure
```

算法原理、稳健性与信息论边界见 `docs/DESIGN.md`。
