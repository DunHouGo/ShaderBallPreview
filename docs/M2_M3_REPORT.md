# M2 / M3 完成汇报

> 版本：v0.0.1（提交 `5d819cb`）
> 汇报日期：2026-12-08
> 验证范围：**仅 macOS（Apple M4）**。Windows 相关实现与验证按项目决策本轮跳过，Windows 侧仍只有 CPU 后端。
> 关联文档：`docs/DEVELOPMENT_PLAN.md`（§10 里程碑、§11 验收）、`docs/USAGE.md`（命令与格式）、`docs/adr/0003-lightweight-artifact.md`

---

## 0. 摘要

| 结论 | 证据 |
|------|------|
| **M2 完成（macOS）**：Metal GPU 与 CPU 双后端可用，EXR/TIFF 全格式覆盖，GPU 失败自动降级 | 512²/64spp **17.9 ms**（预算 120 ms）；CPU 回退 256²/32spp 28 ms（预算 1.5 s）；4/4 测试通过 |
| **M3 完成（macOS）**：批量引擎具备显存/内存保护、原子写、可靠续跑、错误隔离与完整报告 | 1000 套 @512²/16spp **10.4 s / 96 图/s**，1000 条结果齐全，续跑 1000/1000 跳过 |
| **产物约束仍满足 ADR 0003**：单文件、零额外运行时 | 精简版 **683 KB**、`@rpath` 依赖 **0**；完整版 1.06 MB（OpenEXR 可选） |

本轮同时修复了一个**阻断性缺陷**：在 macOS 26+ / MSL 4 上 Metal 着色器此前无法编译，GPU 后端实际不可用（`sbp backends` 仍会列出 metal，但任何渲染都失败）。该问题已修复并纳入测试守护。

---

## 1. 交付范围与版本

| 项 | 内容 |
|----|------|
| 提交 | `5d819cb` feat(m2,m3)：42 文件，+20,919 / −137 行（含 vendored 单头文件与测试素材） |
| 新增源码 | `src/render/tiff_io.{hpp,cpp}`（625 行）、`src/render/exr_tiny.cpp`（87 行） |
| 新增依赖 | `third_party/tinyexr/tinyexr.h`（v1.0.9）、`third_party/miniz/{miniz.c,miniz.h}`（3.0.2，裁剪归档 API） |
| 新增测试 | `tests/unit/tiff_test.cpp`、`tests/unit/batch_test.cpp`，`pipeline_test.cpp` 扩充确定性与 golden |
| 新增工具 | `tools/make_test_textures.py`（独立编码测试素材）、`tools/bench_batch.py`（批量规模压测） |
| 新增基线 | `bench/baseline/macos-arm64-m4.json`、`tests/data/golden/cpu_plank_128_8.png`、`tests/data/tiff/`（9 份样本） |

---

## 2. M2：渲染后端

### 2.1 阻断性缺陷：MSL 4 地址空间规则

| 现象 | 根因 | 处置 |
|------|------|------|
| `sbp render --backend metal` 失败，报 `reference type must have explicit address space qualifier`；`create_backend()` 默认选择直接报错，smoke 测试红 | macOS 26+ 的 Metal 编译器不再接受未限定地址空间的引用类型：`inline V3& operator+=(V3&, V3)`、`env_rotate(const EnvRig&, ...)`、`env_color(const EnvRig&, ...)` | `EnvRig` 改为按值传参；删除 `+=` 运算符，8 处累加改写为显式 `a = a + b`；着色器其余部分逐项保持与 CPU 后端一致 |

修复后 GPU/CPU 一致性未退化：96² 测试 PSNR 44.0 dB（门禁 ≥ 40），环境贴图模式 41.0 dB（门禁 ≥ 35），两次重复渲染字节一致。

### 2.2 降级语义与可观测性

原实现中"GPU 编译进来但初始化失败"会直接中止，`fell_back` 永远是 false。现改为：

1. 按 `vulkan → metal → cpu` 逐项探测；GPU 初始化失败记录原因并继续尝试下一个；
2. 最终 CPU 兜底，`create_backend(selection, std::string* fallback_reason)` 通过新增可选出参回传原因（不破坏既有调用）；
3. `render_preview` 与 batch 的每条结果都写入 `fell_back` / `fallback_reason`；
4. 新增环境变量 `SBP_DISABLE_GPU=1`，用于 CI 与无显卡服务器强制走 CPU（对应验收项 A8）。

实测：

```
$ SBP_DISABLE_GPU=1 sbp render examples/plank_flooring_04 --json ...
backend cpu   fell_back True   reason "GPU backends are disabled by SBP_DISABLE_GPU"
```

### 2.3 格式支持（M2.2 / M2.6）

| 能力 | 状态 | 说明 |
|------|------|------|
| EXR 读取 | 完成 | 两级：内置 tinyexr（NONE/RLE/ZIP/ZIPS/PIZ/PXR24，零依赖）→ 失败再走 OpenEXR（DWAA/DWAB、multipart）；扫描线 + tiled、RGB(A) / 仅 Y |
| EXR 写出 | 完成 | `SaveEXR` fp32 + ZIP；`--out *.exr` 可用 |
| TIFF 读取 | 完成 | 条带/瓦片、chunky；NONE/LZW/Deflate/PackBits；8/16-bit 无符号 + 32-bit 浮点；Predictor 1/2；灰度（含 WhiteIsZero）/RGB/调色板 |
| TIFF 拒绝路径 | 明确报错 | CMYK、YCbCr、JPEG-in-TIFF、CCITT、分平面布局返回 `texture-unreadable`，不静默错解码 |
| 其他 | 保持 | PNG（8/16-bit）、JPEG、BMP、TGA、PSD、GIF、HDR；KTX2 仍未覆盖 |

**关键取舍**：不引入 libtiff（约 2 MB），手写 baseline 子集以守住"单文件无运行时"约束。LZW 使用 TIFF Technical Note 2 的 early-change 变宽规则；解码器用 macOS `sips`（libtiff）生成的两张样本（32²、128²，后者跨 9→10→11 位码宽）逐像素验证，最大偏差为 0。

**EXR 依赖收敛（M2.6）**：`SBP_WITH_EXR` 不再是"必须装 OpenEXR"。

| 形态 | 体积（strip 后） | 非系统 dylib | 可读 EXR |
|------|-----------------|--------------|----------|
| `macos-lite`（无 OpenEXR） | **683 KB** | **0** | NONE/RLE/ZIP/ZIPS/PIZ/PXR24 |
| `macos-release`（找到 OpenEXR） | 1.06 MB | 5 个，约 6.7 MB | 上述 + DWAA/DWAB |

tinyexr + miniz 使单文件增加约 130 KB（miniz 裁掉归档 API 后从 59 KB 降至 25 KB），仍在 800 KB 门禁内。

### 2.4 渲染验收

测试环境：Apple M4，`examples/plank_flooring_04`，`--json` 的 `stats.gpu_ms` 中位数（6 次）。

| 指标 | 预算 | 实测 | 结论 |
|------|------|------|------|
| 单图 512²/64spp | ≤ 120 ms | **17.9 ms** | 6.7× 余量 |
| 单图 512²/16spp（默认） | — | 7.8 ms | — |
| 单图 1024²/32spp | — | 19.1 ms | 与 64spp@512² 等效采样量 |
| CPU 回退 256²/32spp | ≤ 1.5 s | 28–29 ms（墙钟，含解码） | 余量充足 |
| 确定性 | 同输入 10 次像素一致 | CPU 与 Metal 各 10 次 **PNG 字节一致** | 通过（A10） |
| golden 回归 | PSNR ≥ 40 dB | **99.0 dB**（与基准图完全一致） | 通过 |
| GPU/CPU 一致性 | PSNR ≥ 40 dB | 96² 为 44.0 dB；环境模式 41.0 dB | 通过 |

> 注：`sbp render` 打印的 `cpu_ms + gpu_ms` 是墙钟总量（含贴图解码与上传），考察 GPU 计算时间请读 `--json` 的 `stats.gpu_ms`。

---

## 3. M3：批量引擎

### 3.1 引擎加固

| 原有缺陷 | 现状 |
|----------|------|
| `max_in_flight` 仅是字段，没有实现 | 改为计数信号量限制同时 `prepare` 的材质数；`0` 表示跟随 workers；跳过项不占名额 |
| 图片直接写目标路径，崩溃会留下截断文件，续跑会把它当"已完成"跳过 | 写盘改为同目录临时文件 + `rename`；续跑前校验 PNG 8 字节签名，不完整则重渲 |
| `continue_on_error=false` 时未调度的材质没有任何条目，违反"每套一条结果" | 报告预填身份字段；未调度项补 `ErrorCode::Cancelled` 记录，条目数与输入严格相等 |
| 进度回调从多 worker 并发调用，输出可能交叉 | 回调在独立互斥量下串行执行，实测 `done` 严格 1..N 单调 |
| 峰值内存无上报 | `getrusage` 采集峰值 RSS（macOS 字节 / Linux KiB），写入 `BatchReport.peak_rss_bytes` 与 `--json` |

新增命令行参数：`--max-in-flight <n>`、`--no-skip`、`--stop-on-error`。

### 3.2 规模验证

| 场景 | 结果 |
|------|------|
| 1000 套，64px 贴图 ×4，512²/16spp，4 worker | **10.4 s**，**96.3 图/s**，峰值 RSS **43 MB**，1000 条结果齐全、输出文件全部存在 |
| 200 套，512px 贴图 ×4，512²/16spp，4 worker | 3.4 s，58.4 图/s，峰值 RSS 102 MB |
| 续跑（第二次运行） | 1000/1000 全部 `skipped`，0 重渲，0.2 s |
| 错误隔离（10 套正常 + 1 损坏贴图 + 1 缺失路径） | 10 成功 / 2 失败，失败项携带错误码与消息，互不影响 |
| `--stop-on-error`（首项坏） | 13 条结果全在：1 失败 + 12 条 `Cancelled` |
| 截断 PNG 残留 | 被识别为不完整并重渲，未被跳过 |

`max_in_flight` 的取舍（200 套 512px 贴图，4 worker）：

| `--max-in-flight` | 吞吐 | 峰值 RSS |
|---|---|---|
| 1 | 30.2 图/s | 63 MB |
| 2（默认） | 58.7 图/s | 98 MB |
| 4 | 101.3 图/s | 183 MB |

默认 2 面向 2K 贴图与 1.2 GB 显存预算；Apple Silicon 统一内存下可用 `--max-in-flight 4`（或 `0`）再提速约 1.8 倍，已在 `docs/USAGE.md §5` 注明。

---

## 4. 验证证据

### 4.1 构建

- Release 与 lite 均**从零重建**：源码 **0 warning / 0 error**（`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror`）。
  链接阶段仍有 5 条 `ld: building for macOS-13.0, but linking with dylib ... built for newer version 27.2`，
  来自本地源码构建的 OpenEXR（`out/deps/openexr` 按宿主系统版本构建），属依赖构建参数问题，不影响运行。
- 第三方代码统一 `SYSTEM` 包含并单独关闭告警，vendored 代码不参与本项目的警告门禁。
- 预设修正：`macos-release` / `windows-msvc-release` 不再启用未实现的 `SBP_BUILD_PYTHON/MCP`（此前 `cmake --preset macos-release` 会配置失败）。

### 4.2 测试

```
$ ctest --test-dir out/build/macos-release --output-on-failure
1/4 sbp_smoke      Passed
2/4 sbp_pipeline   Passed    (识别、侧车、CPU/Metal 一致性、背景精确值、确定性、golden)
3/4 sbp_texture    Passed    (TIFF 9 份样本 + EXR 往返 + 拒绝路径)
4/4 sbp_batch      Passed    (24 项批量契约断言)
100% tests passed, 0 tests failed out of 4
```

新增断言要点：

| 测试 | 覆盖 |
|------|------|
| `sbp_texture` | raw/LZW/Deflate/PackBits、Predictor 2、大端、瓦片、16-bit、float32、libtiff 交叉验证、截断 TIFF 拒绝、EXR 写出→读回 |
| `sbp_pipeline` | CPU 与 Metal 各自 10 次渲染字节一致；golden PSNR ≥ 40；`--spp` 量化后尺寸/采样正确 |
| `sbp_batch` | 条目数不变量、续跑 100% 跳过、截断输出重渲、错误隔离、stop-on-error 的 `Cancelled` 语义、进度单调、RSS 上报 |

### 4.3 产物门禁

| 门禁 | 阈值 | 实测 |
|------|------|------|
| 精简版单文件 | ≤ 800 KB | 700,368 B（683 KB） |
| 精简版额外 `@rpath` 依赖 | 0 | 0 |
| 完整版二进制 | ≤ 2 MB | 1,113,312 B（1.06 MB；OpenEXR 6.7 MB 单列） |

### 4.4 复现命令

```bash
# 完整构建 + 全部测试
cmake --preset macos-release && cmake --build --preset macos-release
ctest --test-dir out/build/macos-release --output-on-failure

# 精简版与体积门禁
cmake --preset macos-lite && cmake --build --preset macos-lite
strip -x out/build/macos-lite/bin/sbp && stat -f%z out/build/macos-lite/bin/sbp
otool -L out/build/macos-lite/bin/sbp | grep -c '@rpath'   # 期望 0

# 1000 套批量压测（自动校验条目数与续跑）
python3 tools/bench_batch.py --sets 1000 --width 512 --spp 16 --workers 4 --keep

# 重新生成 TIFF/EXR 测试素材（含 sips 的 libtiff 交叉验证样本）
python3 tools/make_test_textures.py --out tests/data/tiff

# 强制 CPU 路径
SBP_DISABLE_GPU=1 sbp render examples/plank_flooring_04 --json --out /tmp/cpu.png
```

> 预设依赖 Ninja；缺省可用 `cmake -S . -B out/verify -DCMAKE_BUILD_TYPE=Release`。

---

## 5. 验收标准对照（`docs/DEVELOPMENT_PLAN.md` §11）

| ID | 验收项 | 本轮结论 |
|----|--------|----------|
| A6 | 无贴图的纯色材质也能出图 | 通过：批量测试中 28 套无绑定材质全部出图（标量回退） |
| A7 | 批量隔离：1 个损坏贴图 + 1 个缺失目录，其余全成功 | 通过（10 + 1 + 1 场景，10/10 成功） |
| A8 | 强制禁用 GPU → CPU 且 `fell_back=true` | 通过（`SBP_DISABLE_GPU=1`） |
| A10 | 同输入连续 10 次渲染像素一致 | 通过（CPU 与 Metal 各自 PNG 字节一致） |
| 单图 512²/64spp ≤ 120 ms | 预算 | 通过（17.9 ms） |
| CPU 回退 256²/32spp ≤ 1.5 s | 预算 | 通过（28 ms） |
| 批量吞吐 ≥ 10 图/s | 预算 | 通过（96 图/s / 58 图/s） |
| 峰值常驻内存 ≤ 512 MB | 预算 | 通过（43 MB / 102 MB） |
| 跨平台一致性 PSNR ≥ 40 dB | 预算 | **未验证**（仅 macOS；需 Windows/D3D12 就位后由 M5 补齐） |
| A1–A5（识别与缓存） | M1 范围 | 未改动；`sbp_pipeline` 每次运行回归 |

---

## 6. 已知限制与风险

| 项 | 影响 | 处理 |
|----|------|------|
| Windows 只有 CPU 后端 | Windows 批量吞吐显著低于 macOS | D3D12 后端待接线（ADR 0003 已定为 Windows 首选） |
| golden 基准仅在 macOS 生成 | Windows CI 跳过该断言 | M5 建立跨平台基线后再启用 |
| `--spp` 为网格量化（`round(sqrt(n))²`，8 实为 9、30 实为 25） | 与直觉值有偏差 | 已在 `RenderSettings` 注释、USAGE、`--json` 的 `stats.samples` 中明确；如需精确采样数需改内核采样序列 |
| `max_in_flight` 默认 2 使 4 worker 无法跑满 | 吞吐约为上限的 58% | 保守值面向 2K 贴图/显存预算；USAGE 给出提速参数 |
| DWA EXR 仍需 OpenEXR | 完整版需随包 5 个 dylib | 仅 DWA 场景；精简版覆盖 ZIP 系 |
| HTJ2K / multipart / deep EXR 未覆盖 | 这类素材报错 | 由 OpenEXR 兜底或明确失败 |
| KTX2 未支持 | 少数素材库不可读 | M6 之后再评估（需 BasisU，成本高） |
| `tools/make_test_textures.py` 自写 LZW 编码器与 libtiff 不互通 | 仅影响测试素材生成的跨平台一致性 | 权威样本由 `sips` 生成并入库；自写样本只用于编解码自洽 |

---

## 7. 后续（M4–M6）

| 阶段 | 待做 | 进入条件 |
|------|------|----------|
| M4 | pybind11 模块、wheel、MCP 7 工具 | 复用 `api.hpp`；预设恢复 `SBP_BUILD_PYTHON/MCP` |
| M5 | 跨平台基线（H-B RTX 3060 / H-C CI）、CI 性能门禁、跨平台 golden | Windows GPU 就位；`bench/baseline/*.json` 按平台落盘 |
| M6 | 打包（zip/wheel）、v0.1.0 tag、发布检查清单 | M4/M5 完成 |
| Windows GPU | D3D12 后端（复用 `IRenderBackend` 与共享参数块） | 与 M4 并行即可，不阻塞发布 |

---

## 附录 A：变更文件（相对 `5d819cb`）

```
M  CMakeLists.txt                      # 接入 tinyexr/miniz、TIFF、C 语言
M  CMakePresets.json                   # 摘除未实现目标，保证 preset 可直接配置
M  shaders/metal/pbr_preview.metal     # MSL 4 地址空间修复
M  src/render/{backend_registry,image_io}.cpp
A  src/render/exr_tiny.cpp             # tinyexr 解码/编码封装
A  src/render/tiff_io.{hpp,cpp}        # 内置 TIFF 解码
M  src/batch/batch.cpp                 # 信号量、原子写、Cancelled 条目、RSS
M  src/cli/main.cpp                    # --max-in-flight / --no-skip / --stop-on-error
M  src/core/api.cpp                    # 降级原因回传
A  tests/unit/{tiff_test,batch_test}.cpp
M  tests/unit/pipeline_test.cpp        # 确定性 + golden
A  tests/data/{tiff,golden}/
A  third_party/{tinyexr,miniz}/
A  tools/{make_test_textures,bench_batch}.py
A  bench/baseline/macos-arm64-m4.json
M  docs/{USAGE,DEVELOPMENT_PLAN,adr/0003-lightweight-artifact}.md, README.md
A  docs/M2_M3_REPORT.md                # 本汇报
```

## 附录 B：性能基线摘要（`bench/baseline/macos-arm64-m4.json`）

```json
{
  "hardware": "Apple M4",
  "render": {"512@16spp": 7.8, "512@64spp": 17.9, "1024@32spp": 19.1, "cpu_256@32spp_wall": 29.4},
  "batch":  {"sets": 1000, "total_ms": 10389, "throughput_per_s": 96.26, "peak_rss_bytes": 45088768},
  "artifact": {"lite_bytes": 700368, "release_bytes": 1113312, "openexr_dylibs_bytes": 6700000}
}
```

> 单位：毫秒（除注明外）；数据来自单机单次测量，M5 将补齐 p50/p95 与多平台对照。

---

## 附录 C：GUI 编辑器（2026-12-08 追加，M2.7）

在 M2/M3 之后追加了一个独立可执行体 `sbp-gui`，用于直观观察预览与调整灯光。

| 项 | 内容 |
|----|------|
| 技术选型 | Dear ImGui 1.91.8 + Metal，原生 NSWindow/MTKView；静态链接，无额外运行时 |
| 产物体积 | `sbp-gui` 2.0 MB（与 `sbp` 分离；`macos-lite` 不构建） |
| 交互模型 | 拖动 → 640px/4spp 草稿（60 ms 合并）；停止 320 ms → 当前宽高与 spp 的全质量渲染 |
| 渲染路径 | 后台 worker 持有后端与已 prepare 的材质，仅材质/环境变化才重新解码；UI 不阻塞 |
| 功能 | 套图扫描/切换、灯光（主光方位/仰角/强度/尺寸/颜色、补光、轮廓、平坦环境、地面）、环境贴图、背景与相机、平铺/法线/置换、Metal/CPU 切换、PNG/EXR 导出、预设保存/应用/删除、恢复默认 |
| 配置互通 | 预设使用 `settings_io` 的 JSON schema（新增 `sbp_settings` 测试 5 项断言），M4 的 Python/MCP 将复用 |
| 验证方式 | `sbp-gui --capture out.png` 在离屏 1440×900 纹理渲染 UI 并写 PNG，规避屏幕录制权限；实测首帧 640² 草稿 107 ms、全质量 768²/16spp 14.8 ms |
| 已知限制 | 不含材质编辑/节点图；Windows 无 GUI；中文字形运行时从系统 PingFang 加载（不分发字体） |

截图见 `docs/images/gui_editor_studio.png` 与 `docs/images/gui_editor_warm.png`（后者由 `--settings` 载入暖光预设生成，同时验证了预设链路）。
