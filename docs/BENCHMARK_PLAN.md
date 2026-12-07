# 性能基准测试方案

> 目标：用可复现的度量证明三件事——**轻**（依赖与体积小）、**快**（单图与批量的延迟预算）、**稳**（多次运行与跨平台一致）。  
> 对应验收项：`docs/DEVELOPMENT_PLAN.md` §11.2、§12。

---

## 1. 判定原则

1. **只认 p95，不看均值。** 批量场景的性能由尾部延迟决定；均值会被快速路径掩盖。
2. **冷/热分离。** 进程冷启动（含驱动初始化、HDRI 上传）与进程内稳态（复用后端）分别计量，混在一起没有决策价值。
3. **预算先立、实测后校。** 本文件的数字是 M0 预算；M5 实测后写入 `bench/baseline/`，偏差 > 20% 必须给出取舍结论，不得静默放宽。
4. **对照必须同机。** 与 Blender / pyrender 的对比只在同一台机器、同一素材集、同一分辨率下成立。

---

## 2. 参考硬件

| 代号 | 配置 | 用途 |
|------|------|------|
| H-A | Apple M2 Pro / 16 GB / macOS 14+ | macOS 主基线 |
| H-B | i7-12700 / 32 GB / RTX 3060 12 GB / Windows 11 | Windows 主基线 |
| H-C | CI 4 vCPU / 无 GPU（GitHub Actions runner） | CPU 回退与检测路径 |
| H-D | 低端集显（Intel Iris Xe 或 Apple M1 8 GB） | 降级体验下限 |

每份结果必须记录：CPU/GPU 型号、驱动或系统版本、编译器版本、构建类型、素材集哈希。

---

## 3. 场景矩阵

| ID | 场景 | 输入 | 变量 | 观测 |
|----|------|------|------|------|
| S1 | 冷检测 | 1 / 100 / 1000 套，删净侧车 | 规模 | 总耗时、每套 p50/p95 |
| S2 | 热检测 | 同上，侧车齐全 | 规模 | 命中率、每套耗时（目标 ≤0.3 ms） |
| S3 | 分辨率 | 256²/512²/1024²，64 spp，6×2K | 像素数 | GPU ms、CPU ms、VRAM |
| S4 | 采样数 | 8/16/32/64/128 spp，512² | spp | 耗时曲线 + SSIM（对 512 spp 参考图） |
| S5 | 批量规模 | 10/100/1000 套，512²，4 worker | 规模 | 吞吐（图/s）、峰值 RSS/VRAM |
| S6 | 并发度 | 1/2/4/8 worker，100 套 | worker 数 | 吞吐拐点、OOM 边界 |
| S7 | 贴图规模 | 1K/2K/4K ×6 张 | 分辨率 | 上传耗时、显存占用、单图耗时 |
| S8 | 冷启动 | 空库单图 | — | 进程启动→首字节 PNG 写出 |

---

## 4. 指标定义

| 指标 | 定义 | 采集 |
|------|------|------|
| `cold_to_first_image_ms` | 进程 `main` 进入 → 输出文件落盘完成 | 端到端脚本打点 |
| `render_ms_p50/p95` | 单次 `render()` 墙钟 | 进程内 `ScopedTimer` 累积后导出 JSON |
| `gpu_ms` | 命令缓冲时间戳差值（pass 边界） | `vkCmdWriteTimestamp2` |
| `detect_ms_per_set` | `detect_tree` 总耗时 / 套数 | 同上 |
| `throughput_per_s` | 成功图数 / 批量总耗时 | `BatchReport.throughput_per_s` |
| `peak_rss_bytes` | 进程峰值常驻集 | macOS/Linux：`/usr/bin/time -l`、`ru_maxrss`；Windows：`PeakWorkingSet64` |
| `peak_vram_bytes` | 设备本地堆峰值 | Vulkan 分配器统计（自建计数，非驱动报告） |
| `binary_size_bytes` | Release + strip 后 CLI 体积 | `stat` |
| `ssim` / `psnr` | 与参考图的相似度 | 自研 `tools/img_metrics.py`（纯 NumPy 实现，无 OpenCV 依赖） |
| `pixel_hash` | 输出 PNG 解码后像素 SHA256 | 确定性验证 |

---

## 5. 工具与采集命令

### 5.1 微基准（Google Benchmark）

```bash
cmake --preset bench
cmake --build --preset bench -j
./out/bench/bin/sbp_micro_bench --benchmark_repetitions=10 \
    --benchmark_report_aggregates_only=true \
    --benchmark_out=bench/results/raw/micro.json --benchmark_out_format=json
```

覆盖对象（均为纯 CPU、可在 H-C 运行）：

- `detect/L1_tokenize`：单文件名切分（纳秒级）
- `detect/rule_eval`：单套规则求值（微秒级）
- `detect/one_set` / `detect/cached_one_set`：冷/热单套
- `serialize/write_read`：侧车往返（含原子 rename）
- `fingerprint/hash64`：10 MB 贴图指纹

### 5.2 端到端（hyperfine）

```bash
# 冷启动 + 单图
hyperfine --warmup 3 --runs 30 \
  --export-json bench/results/raw/s8_cold.json \
  'sbp render tests/data/polyhaven/rock_boulder_02 --out out/a.png --width 512 --spp 64'

# 批量 1000 套
hyperfine --warmup 1 --runs 10 \
  --export-json bench/results/raw/s5_batch1000.json \
  'sbp batch tests/data/corpus --out out/renders --width 512 --spp 64 --workers 4 --quiet'
```

`hyperfine` 不可用时回退到 `bench/e2e/run_bench.py`（自研，输出同结构 JSON）。

### 5.3 资源

```bash
# macOS：最大常驻集（单位字节）
/usr/bin/time -l sbp batch ... 2>&1 | grep "maximum resident set size"

# Linux
/usr/bin/time -v sbp batch ...

# Windows（进程内上报，CLI --json 输出 peak_rss_bytes）
sbp batch ... --json | jq .peak_rss_bytes
```

### 5.4 GPU 内视

- M2 调优期：RenderDoc（Windows）/ Xcode GPU Capture（macOS）逐 pass 截图。
- 自动化：时间戳查询导出 `passes: {shadow, ibl_prefilter, gbuffer, shade, tonemap, readback}` 的 JSON。

---

## 6. 统计方法

1. 每场景 ≥ 30 次（批量 1000 套 ≥ 10 次），丢弃前 3 次预热。
2. 报告 P50 / P95 / 标准差，不报告单次最优值。
3. 异常值处理：超出 `P50 ± 3σ` 的样本剔除并计数，剔除比例 > 10% 视为测量环境不稳定，需重测。
4. macOS 需关闭"低电量模式"，Windows 需固定高性能电源计划；测量期间禁止其他 GPU 负载。
5. 跨平台对比使用同一素材集与同参数，仅比较 PSNR/SSIM 与归一化耗时（ms/百万像素）。

---

## 7. 预算与门禁

| 场景 | 指标 | 预算 | 硬件 | CI 门禁 |
|------|------|------|------|---------|
| S8 | cold_to_first_image | ≤ 2000 ms | H-A/H-B | 仅夜间 |
| S3 | render 512²/64spp p95 | ≤ 120 ms (H-A) / ≤ 80 ms (H-B) | 主基线 | 夜间 ±10% |
| S3 | render 1024²/64spp p95 | ≤ 450 ms | H-B | 夜间 ±15% |
| S4 | 默认 spp 决策 | SSIM ≥ 0.98 vs 512 spp | — | 发版前人工确认 |
| S1 | detect 冷 p95 | ≤ 3 ms/套 | H-A | PR（40 套子集）±10% |
| S2 | detect 热 p95 | ≤ 0.3 ms/套 | H-A | PR ±10% |
| S5 | 批量吞吐 | ≥ 10 图/s | H-B | 夜间 |
| S5 | peak_rss（检测 1000 套） | ≤ 512 MB | H-C | PR |
| S7 | peak_vram（6×2K） | ≤ 1200 MB | H-B | 夜间 |
| — | CLI 二进制 | ≤ 12 MB | 两平台 | PR |
| — | CPU 回退 256²/32spp p95 | ≤ 1500 ms | H-C | PR |

门禁实现：`tools/bench_gate.py --baseline bench/baseline/<platform>.json --current <raw.json>`，超阈值退出码 1 并打印退化项与置信区间。

---

## 8. 对照实验（证明"轻量且快"）

| 对照对象 | 度量 | 预期结论 |
|----------|------|---------|
| Blender 4.x headless `--background --render-frame` | 单图墙钟、安装体积 | 同图同分辨率下 SBP 应快 3–10×，体积小 100× 量级 |
| `pyrender` + `trimesh`（CPU/EGL） | 单图墙钟、依赖树 | SBP 应快 2× 以上且不依赖 Python 运行时 |
| `usdview`/Hydra 离屏（若可得） | 冷启动、单图 | 说明重型管线的启动成本 |
| 纯 CPU 路径（本项目的 `render.cpu`） | 单图墙钟 | 量化 GPU 加速比，作为"GPU 优先"决策的证据 |

记录方式：同机、同素材、同 512²/64spp，输出一张对比表（版本、体积、单图 p50/p95、峰值内存）。对照实验仅在发版前执行，不进入日常 CI。

---

## 9. 画质—性能权衡

目标是在默认参数下达到"肉眼无差异"。方法：

1. 以 512² / 512 spp 作为参考图（离线渲染，允许分钟级）。
2. 对 `spp ∈ {8,16,32,64,128}` 各渲染 20 套代表性材质（金属、粗糙、透明、法线细节强）。
3. 计算 SSIM 与 PSNR，绘制耗时—SSIM 曲线。
4. 取 SSIM ≥ 0.98 的最小 spp 作为默认值；若 32 spp 已满足，则默认下调以换取批量吞吐。
5. 结论写入 `docs/QUALITY_TUNING.md`（M5 产出），并在 `RenderSettings::spp` 的注释中同步。

---

## 10. 回归基线管理

`bench/baseline/<platform>.json` 结构：

```json
{
  "platform": "macos-arm64-m2pro",
  "recorded_at": "2026-12-20T10:00:00Z",
  "version": "0.1.0",
  "git_sha": "abc1234",
  "hardware": { "cpu": "Apple M2 Pro", "gpu": "M2 Pro 19-core", "os": "macOS 14.5" },
  "metrics": {
    "render_512_64_p95_ms": 96.3,
    "detect_cold_p95_ms": 2.41,
    "detect_warm_p95_ms": 0.22,
    "batch_throughput_per_s": 12.8
  }
}
```

规则：

- 基线只在**同一硬件**上覆盖，跨硬件比较无意义。
- 更新基线需在 PR 中说明原因（例如新增 IBL 预过滤导致耗时上升但画质提升），并附新旧对比。
- 生成基线用 `--record-baseline`，禁止手改数字。

---

## 11. 报告模板（发版前必填）

```
版本 / commit：
硬件：
场景摘要（S3/S5/S8 三项关键数字）：
与上一版对比（% 变化，含置信区间）：
跨平台一致性（PSNR）：
体积变化：
未达标项与取舍说明：
```

---

## 12. 局限与注意事项

1. **MoltenVK 与原生驱动的差异**：macOS 上的预过滤与采样精度可能略低于 Windows，跨平台一致性以 PSNR ≥ 40 dB 为验收，而非逐像素相等。
2. **CI 噪声**：共享 runner 的 CPU 抖动可达 20%，因此 PR 门禁只跑检测与体积两项（噪声小），渲染门禁放夜间自托管机器。
3. **热降频**：连续 30 次 1024² 渲染可能触发降频，长序列测试需插入 2 s 间隔并记录温度/频率（如可得）。
4. **显存统计口径**：自建计数不含驱动内部开销，比系统工具报数偏低，报告中需注明口径。
