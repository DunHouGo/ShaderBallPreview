# ADR 0004：整体改写为 Rust 的可行性评估

- 状态：评估完成（结论：**不改写**；以 C ABI 复用核心，供 Rust 资产浏览器调用）
- 日期：2026-12-08
- 相关：ADR 0003（轻量产物）、`docs/DEVELOPMENT_PLAN.md` G7（精简版 ≤ 800 KB）、`bench/baseline/macos-arm64-m4.json`

## 背景

资产浏览器是 Rust 写的，需要与本项目的识别/预览能力打通。问题有两层，必须先分开：

1. **能力复用**：浏览器要「识别套图 + 出缩略图」，需要一个可调用的接口。
2. **语言统一**：是否把整个仓库改写为 Rust，只维护一门语言、一套工具链。

第 1 层是需求，第 2 层只是实现手段之一。本 ADR 用同一台机器、同一批素材量两者，再给决策。

## 实测环境

Apple M4 / macOS 27.2，AppleClang（`cmake --preset` 同款 Release 系配置）与 rustc 1.99.0（`opt-level=3`、`lto=fat`、`codegen-units=1`、`panic=abort`、`strip=symbols`）。
素材为仓库自带的 `examples/plank_flooring_04`（1024² JPG/PNG/EXR）。
Rust 侧探针位于仓库外（`/tmp/sbp-rust-probe`），只做度量，不进入产物。

## 实测结果

### 1. 产物尺寸（第一判据，G7 门禁 ≤ 800 KB）

| 形态 | 体积 | 说明 |
|------|------|------|
| C++ `macos-lite`（现状） | **700,368 B** | 全部解码 + 识别 + 批量 + Metal + CPU 后端 |
| C++ `macos-release` | 1,113,312 B | 同上 + OpenEXR |
| C++ `sbp-gui` | 1,991,640 B | ImGui + AppKit + Metal，共享引擎 |
| Rust：解码栈（png/jpeg/serde/rayon/walkdir，无 clap/exr/tiff） | 585,120 B | **只有解码与调度，没有渲染器、没有识别器** |
| Rust：+ clap | 800,384 B | 已顶到 800 KB 门禁 |
| Rust：+ exr crate | 1,064,704 B | |
| Rust：+ tiff crate | 1,495,200 B | 全部 codec |
| Rust：全部 codec + `opt-level=z` | 1,183,856 B | 体积优先档，仍超门禁 48% |
| Rust：egui + wgpu 的 GUI 外壳 | 5,340,064 B | 仅一个面板 + 列表，**不含预览渲染器** |

增量归因（相对 585 KB 基线）：clap ≈ +215 KB、tiff ≈ +215 KB、exr ≈ +480 KB。

结论：Rust 化的**解码栈单独**就已经等于 C++ 全部产物的 84%；功能补齐后 CLI 落在 **1.2–1.5 MB**，是同功能 C++ 的 1.7–2.1 倍；GUI 路线（egui/wgpu）是 5.3 MB，为现状 2.0 MB 的 2.7 倍。

### 2. 解码性能（1024² 贴图，15 次中位数）

| 素材 | C++（stb / tinyexr） | Rust（zune-jpeg / png / exr） |
|------|---------------------|------------------------------|
| diff_1k.jpg（BaseColor） | 6.269 ms | **4.921 ms** |
| arm_1k.jpg（ARM 打包） | 7.442 ms | **4.883 ms** |
| disp_1k.png | 6.720 ms | **3.566 ms** |
| nor_gl_1k.exr（ZIP 系） | 读取失败（tinyexr 报 unknown compression） | **3.081 ms** |
| rough_1k.exr | 读取失败 | 读取失败（DWA 类） |

Rust 解码快 21%–47%，且本机素材上覆盖度更高。这条对批量吞吐有实际意义：1000 套 10.4 s 的用例里，单套约 41 ms/worker，其中 GPU 只占 7.8 ms，**其余是解码 + 识别 + 上传**。

### 3. 进程启动（`version` 子命令，15 次中位数）

| 实现 | 冷启动 |
|------|--------|
| C++ `sbp`（1.1 MB，链接 5 个 OpenEXR dylib） | 6.30 ms |
| Rust 探针（静态，无动态库） | **2.99 ms** |

Rust 静态链接省掉 dyld 依赖解析，启动更快；G7 的「冷启动到首图 ≤ 2 s」本来就不是瓶颈（首帧主要耗在 MSL 运行时编译，见下）。

### 4. GPU 时间（同一份 MSL，Rust 侧真机派发）

用 `objc2-metal` 在 Rust 里编译 `shaders/metal/pbr_preview.metal` 原文（与 C++ 同一份内核），512²/16 spp、1K 贴图：

| 观测 | 数值 |
|------|------|
| MSL 运行时编译 + pipeline（进程首次） | 217.8 ms |
| 首帧 `gpu_ms`（冷，GPU 未升频） | 9.06 ms |
| 稳定后 `gpu_ms` | 2.05–2.9 ms（中位 2.88 ms） |
| C++ 单次 `sbp render` 的 `gpu_ms`（同为冷启动） | 8.13 ms |

结论：**GPU 时间由 MSL 与驱动决定，与宿主语言无关**。C++ 的 8.13 ms 与 Rust 冷首帧 9.06 ms 的差异来自 DVFS 升频，而不是绑定层；把同一批任务连跑后两者都落到 2–3 ms。这条同时说明 README 里的 7.8 ms 是「冷启动单发」口径，热态的真实成本更低。

### 5. 构建与依赖维护

| 指标 | C++ 现状 | Rust 探针 |
|------|---------|-----------|
| 全量干净构建 | **5.09 s**（Ninja -j8，lite + tests） | 27.75 s（75 个 crate） |
| 改一个源文件的增量 | **1.03 s** | 9.68 s（fat LTO 重链接） |
| 直接依赖 | 5 个 vendored 单头库（stb/tinyexr/miniz/nlohmann/ImGui），**0 个传递依赖** | 9 个直接，75 个传递 |
| 供应链面 | 代码入库、无版本解析、无锁文件漂移 | crates.io + 锁文件 + 审计（`cargo audit`） |
| Windows | MSVC 预设已通（CPU 后端） | 需装 x86_64 目标；D3D12 绑定与生态远不如 Metal，`windows` crate 只提供原始 COM 绑定 |

GUI 是维护成本最集中处：现状 1,445 行 Objective-C++（AppKit + ImGui + Metal），改写路径只有两条——`imgui-rs`（保留同一套 UI 代码结构，需自写 Metal 渲染器胶水）或 `egui`（重写 UI，且 5.3 MB 起步 + wgpu 与现有 Metal 后端二选一）。两条都要重做 120 fps 拖动/离屏截图/原生面板这些已经调好的行为。

## 决策

### 采纳：C ABI 复用（方案 A）

把 `include/sbp/api.hpp` 的三个入口（`detect_folder` / `render_preview` / `run_batch`）包一层 extern "C" 静态库（`libsbp_c.a`），输入输出走 opaque handle + UTF-8 JSON + 图像字节，Rust 侧用 `bindgen` 或手写 `extern` 声明调用。

理由：

- 需求是「浏览器能识别 + 出图」，不是「仓库是 Rust」。C ABI 面很小（3 个函数 + 2 个回调），且 `Result<T>`/`ErrorCode` 已经天然适合 C 边界（不抛异常）。
- **零性能损失**：路径仍是 Metal 计算派发，Rust 只负责调用与解码图片；GPU 时间不变，CPU 侧可以继续用 Rust 更快的解码器（浏览器自己解码，或交给引擎）。
- **尺寸不变**：`sbp` 与 `sbp-gui` 保持 700 KB / 2.0 MB，G7 与 ADR 0003 的「拷贝即用」不动。
- 两语言并存但耦合面固定：C ABI 一旦冻结，C++ 侧内部重构不影响 Rust。

成本：约 1–2 天（shim + 头文件 + 一个 Rust FFI 集成测试 + CI 里跑一次调用）。

### 备选：核心下沉（方案 B）

若未来希望浏览器与 CLI 共享**识别规则与解码**（而不是走进程/FFI），把 `pbr`（detector/serializer/profile）与 `render` 的解码部分做成一个 Rust crate（`sbp-core`），CLI 仍用 C++ 版。

收益：浏览器直接 `cargo add sbp-core`，无 FFI；尺寸只看浏览器，不受 G7 约束。
成本：识别逻辑双实现或双绑定之一，必须靠 `tests/data` 的标注语料 + golden JSON 做一致性回归，否则两套规则会漂移（违反「三条入口共享一份语义」）。

### 不采纳：全量改写（方案 C）

- 工期：源码 7,858 行（GUI 1,445、Metal 585）。按 1:1 迁移估 4–6 周，其中 GUI 与 Windows D3D12 是主要不确定项。
- 尺寸：CLI 1.2–1.5 MB、GUI 5 MB+，直接违反 G7 与 ADR 0003 的第一判据。
- 收益（性能）：基本没有——GPU 不变，解码与启动略快，对端到端 8 ms 的用例是噪声级。
- 只有在「团队明确只维护一门语言」时才值得，且需要先修订 G7。

## 后果

正面：

- 资产浏览器 1–2 天即可获得预览能力，不必等重写。
- 现有 5 项 ctest、golden 图、PSNR 对照（GPU↔CPU 67 dB）全部继续有效。
- 产物尺寸与启动保持 ADR 0003 的承诺。

负面：

- 仓库仍是 C++/ObjC++，团队要维护两套工具链；CMake 与 Cargo 各一套 CI。
- C ABI 需要版本化（`sbp_c_api_version()`），一旦 Rust 侧依赖它，就不能随意改结构体布局。

## 复查触发条件

1. **需要零拷贝共享 GPU 纹理**（浏览器与预览在同一进程、同一 `MTLDevice` 上直接共享 drawable/纹理）→ 走方案 B，FFI 传 `id<MTLTexture>` 比传 PNG 字节更合理。
2. **G7 放宽**（例如按安装包而非单文件计，或接受 ≤ 2 MB）→ 方案 C 的尺寸障碍消失，重新评估。
3. **需要 Linux 目标** → Rust（wgpu）比自写 Vulkan 更划算，重新评估；当前 ADR 0003 已排除 Linux。
4. **Rust GUI 能满足 120 fps 拖动 + 原生外观**（`imgui-rs` + Metal 需实测体积与延迟，本 ADR 只测了 egui/wgpu 的 5.3 MB 下限）→ 若实测 ≤ 2.5 MB 且交互达标，方案 C 的 GUI 部分风险下降。

## 复现命令

```bash
# C++ 尺寸与构建耗时
cmake -S . -B /tmp/cppbuild -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel -DSBP_WITH_EXR=OFF -DSBP_BUILD_GUI=OFF
time cmake --build /tmp/cppbuild -j 8
stat -f%z out/build/macos-lite/bin/sbp

# Rust 尺寸矩阵（探针在仓库外，见 ADR 正文）
cargo build --release --no-default-features --features "cli,exr,tiff"
cargo build --release --no-default-features            # 解码栈基线
cargo build --profile small --no-default-features --features "cli,exr,tiff"

# 解码对照：C++ stb/tinyexr 与 Rust zune-jpeg/png/exr 各跑 15 次取中位
# GPU 对照：objc2-metal 编译同一份 MSL，读 commandBuffer.GPUStartTime/GPUEndTime
```
