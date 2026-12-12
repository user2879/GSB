# AstroNotify 整流内核

把上游连写的天文瞬变通知流整流为值班终端可直接下发的当前有效目标集合：
任意字节切分等价、修订序号仲裁、撤销/再确认唯一净结算、质量类别与字节
位置可定位、中文与转义原样还原、摘要同步、撤销时延与吞吐/内存达标。

完整线格式、状态机、输出契约与验收数据见 [`docs/PROTOCOL.md`](docs/PROTOCOL.md)。

## 快速开始

```bash
# 构建 + 20 个 GoogleTest 用例 + 生成语料 + 162 项零差异验收
tools/run_acceptance.sh
```

单独构建与测试：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

生成确定性语料（functional 边界集 / standard 8 MiB / large 20 MiB）：

```bash
./build/astro_gen work/corpus/large/stream.bin \
                 work/corpus/large/manifest.json \
                 work/corpus/large/categories.txt large 20261212
```

整流并按目标回查：

```bash
./build/astro_rectify work/corpus/large/stream.bin work/out chunk:1024 \
    --categories work/corpus/large/categories.txt
./build/astro_rectify work/corpus/functional/stream.bin work/out-full full \
    --categories work/corpus/functional/categories.txt --query F008
```

切分模式：`byte`、`bytes:<n>`、`chunk:<KiB>`（默认 1024）、`full`。

## 验收结论（本机）

- 3 个语料 × 8 种切分 = 24 次整流，与独立生成的编排清单逐条零差异；
  162 项检查全部通过（`work/acceptance/report.json`）。
- large（20.39 MiB / 3269 份通知 / 1904 目标 / 566 次撤销退出）：
  `chunk:1024` 约 149–200 MiB/s、峰值 RSS 约 39 MiB；撤销退出 P95 约
  1–2 µs、Max < 0.3 ms（阈值 120 ms / 400 ms）。
- 全部输出无 U+FFFD；未知 ID 回查返回 `UNKNOWN/known=false`；已撤销目标
  返回最后生效修订号与撤销理由。

根目录 `README.md` 是反馈平台同步的原始题面，未改动。
