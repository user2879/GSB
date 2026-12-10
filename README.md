# 粉末衍射候选反射有界筛选内核

面向本机批量衍射语料的 C++17 筛选程序：为每个索引从数百个候选反射中选出分值最低的一小撮，给出确定性次序、边界状态、参考口径核对结果和整批汇总。实现只依赖 C++ 标准库与 POSIX 线程。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

只有 `make` 的环境也可直接构建：

```bash
make -j
make test
```

此时两个程序位于仓库根目录，分别为 `./diffraction_filter` 与 `./diffraction_reference`。

生成两个程序：

- `build/diffraction_filter`：批量筛选主程序。
- `build/diffraction_reference`：逐候选高精度参考结果生成器。

## 快速运行

```bash
./build/diffraction_filter \
  --input corpus.jsonl \
  --reference reference.jsonl \
  --output results.json \
  --top-k 12 \
  --threads 8
```

`--input` 支持 UTF-8 JSONL，也支持顶层 JSON 数组文件；若传入目录，会优先查找 `corpus.jsonl`、`indices.jsonl`、`diffraction.jsonl`。未显式给出 `--reference` 时，会尝试发现同目录下的 `reference.jsonl`、`reference.json`、`golden.jsonl` 或 `golden.json`。

## 语料格式

每行一个索引记录。最小示例：

```json
{"index_id":"idx-0001","intensities":[0.0,2.1,8.5,3.2,0.0],"metadata":{"axis_start":0.0,"axis_step":1.0,"profile_sigma_bins":1.2},"candidates":[{"reflection_id":"hkl-100","geometry":{"position":2.0,"sigma":1.1,"amplitude":20.0}},{"reflection_id":"hkl-200","geometry":{"position":12.5,"sigma":1.4,"amplitude":35.0}}]}
```

字段约定：

- `index_id`：批内唯一索引标识；别名 `indexId`、`sample_id`、`id`。
- `intensities`：双精度强度数组，业务长度 64 至 4096；允许包含全零、重复值和单个非零位置。
- `metadata.axis_start`、`metadata.axis_step`：数组坐标到反射几何坐标的映射，默认 `0`、`1`。
- `metadata.profile_sigma_bins`：候选未给 `sigma` 时的默认峰宽，单位为数组格。
- `metadata.wavelength`：可选，单位与 `d_spacing` 一致；候选仅给 `d_spacing` 时用 Bragg 关系换算到 `2theta` 度。
- `top_k`：可选，索引级入选候选数；命令行 `--top-k` 优先于记录值，记录值优先于默认值 8。
- `candidates`：候选反射数组。`reflection_id` 在索引内唯一。
- `geometry`：几何参数。推荐对象形式 `{"position":...,"sigma":...,"amplitude":...}`；也接受 `[position, sigma_bins, amplitude]`。`fwhm` 会换算为 `sigma`，`d_spacing` 会按波长换算位置。
- `geometry.peaks`：可选多峰数组，每个元素使用上述对象字段；各峰叠加成一个候选模板。
- `profile`/`template`：可选显式模板数组，长度必须等于强度数组长度。

定位字段支持 `position`、`center`、`two_theta`、`2theta`、`angle`、`x`、`bin`；峰宽支持 `sigma`、`width`、`profile_sigma`、`fwhm`；幅度支持 `amplitude`、`intensity`、`relative_intensity`、`structure_factor`、`multiplicity`、`weight`。

## 匹配与排序口径

每个候选反射先转成一个与强度数组等长的理论峰模板。单峰模板为截断到 `±8 sigma` 的高斯峰；多峰模板为各峰之和；显式模板直接使用。设实测向量为 `x`、候选模板为 `y`，二者各自的 L2 范数归一化（零向量保持零向量），分值为：

```text
score = 0.5 * sum_i (x_i / ||x|| - y_i / ||y||)^2
```

因此分值为 0 表示形状完全一致，分值越小越优先；全零强度索引对所有非零模板给出相同分值 0.5，再按候选标识稳定决断。同一索引内按 `(score ASC, reflection_id ASC)` 排序，选择前 `top_k` 个。计算不依赖批内位置、线程数或输入行顺序。

## 参考口径

参考文件可为 JSONL，也可为 JSON 数组或含 `indices` 数组的对象：

```json
{"index_id":"idx-0001","candidates":[{"reflection_id":"hkl-100","score":0.001234}]}
```

可用独立高精度路径生成参考文件，使用 `long double` 与全数组直接累加：

```bash
./build/diffraction_reference corpus.jsonl reference.jsonl --top-k 12
```

筛选程序逐索引核对成员集合和分值：成员缺失、成员多出或任一 `|score-reference_score| > 1e-6` 均记为 `reference.status = "mismatch"`，并把该索引转入需复核。参考文件缺失某个索引时记为 `absent`，不会伪造核对通过。

## 状态与汇总

每个索引都有 `status`、`decision`、`boundary_flags` 和候选数组。

边界状态：

- `boundary_all_zero`：整组强度全为零。
- `boundary_repeated_intensity`：至少两个位置的强度位模式完全相同。
- `boundary_single_nonzero`：仅一个位置非零。

上述索引均保留自身标识、候选和分值，`decision` 为 `review`；`boundary_flags` 会列出同时成立的所有边界形态。

错误状态（`decision = undeterminable`）：

- `invalid_length`：长度不在 64 至 4096。
- `non_finite_intensity`：强度含 NaN 或无穷。
- `missing_geometry` / `invalid_geometry`：候选几何缺失、非有限、峰宽非正或模板非法。
- `invalid_json`、`invalid_index_id`、`invalid_intensities`、`invalid_metadata`、`invalid_candidates`、`invalid_candidate`、`duplicate_candidate_id`、`no_candidates`：该索引自身结构错误。
- `no_usable_geometry`：候选存在但没有任何模板能在数组范围内产生有限分值。

错误按索引隔离，其余索引继续计算。结果按 `index_id` 排序，因而改变输入行顺序只会改变读取顺序，不会改变索引归属或分值。

整批 `summary` 包含：

- `total_indices`、`usable_indices`、`review_indices`、`undeterminable_indices`，三者之和恒等于总数。
- 三类边界计数、非法索引计数。
- `reference_checked`、`reference_matched`、`reference_mismatched`、`reference_absent`。
- `elapsed_ms`、`peak_rss_mib`，其中峰值常驻内存由 `getrusage(RUSAGE_SELF)` 获取。

## 一键验收

脚本会生成含边界索引和非法索引的语料，生成高精度参考，并核验 120×512、800×512、800×2048 三档正确性、顺序无关性、耗时与峰值内存：

```bash
python3 tools/acceptance.py \
  --binary build/diffraction_filter \
  --reference-writer build/diffraction_reference \
  --top-k 12
```

只做小批和顺序检查时加 `--skip-large`。保留生成的语料时加 `--keep`。

本机实测（WSL Ubuntu，`g++ 11.4`，8 线程，每索引 400 候选）：120×512 约 0.14 s；800×512 约 0.93 s、峰值约 8 MiB；800×2048 约 1.35 s、峰值约 8 MiB。所有可计算索引的参考成员与分值均一致，边界索引入结果且计数闭合。

## 目录

```text
include/diffraction/     公开数据结构与接口
src/json.cpp             标准库 JSON 解析器
src/model.cpp            语料字段解析、别名与错误分类
src/scorer.cpp           模板构造、快速/高精度打分、top-k 与状态判定
src/io.cpp               流式 JSONL/JSON 数组读取、参考文件与路径发现
src/main.cpp             线程池、参考核对、结果与汇总序列化
src/reference_main.cpp   独立高精度参考生成器
tests/test_filter.cpp    单元测试
tools/generate_corpus.py 确定性语料生成器
tools/acceptance.py      端到端验收与性能实测
```
