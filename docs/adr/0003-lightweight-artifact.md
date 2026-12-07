# ADR 0003：把「轻量」定义为最终产物，并据此收敛技术栈

- 状态：已接受
- 日期：2026-12-08
- 相关：ADR 0001（Vulkan 决策）、ADR 0002（Metal 后端）、`CMakePresets.json`、`docs/USAGE.md`

## 背景

早期把「轻量」理解为算法与依赖的轻：单头文件库、无重型框架、代码量小。产品侧的定义更严格：

> **轻量 = 交付给用户的最终产物**：单个可执行文件、无额外运行时、无安装器、拷贝即用；
> 体积与依赖数量是一等指标。

这条定义会改变技术栈的取舍：评判标准从「代码是否优雅」变成「装到用户机器上有多少字节、多少依赖」。

## 实测基线（Apple M4 / macOS，Release 系）

| 产物形态 | 体积 | 额外依赖 | 说明 |
|---------|------|---------|------|
| 精简版（`macos-lite`：MinSizeRel + strip + 无 EXR） | **564 KB** | 0 个 `@rpath` 依赖 | 单文件；Metal 为系统框架 |
| 完整版（默认：含 EXR） | 939 KB | 5 个 dylib，合计 **6.7 MB** | OpenEXR + Imath + Iex + IlmThread + OpenEXRCore |
| 其中内嵌 MSL 着色器 | ≈ 15 KB | — | 运行时编译，无 `.metallib` 文件 |
| 源码规模 | 5.2 k 行 C++/MSL | — | 不含 third_party 单头文件 |

结论：真正决定产物大小的是 **OpenEXR**，不是渲染后端。

## 决策

### 1. 渲染后端坚持平台原生，不引入跨平台运行时

| 方案 | 产物成本 | 覆盖 | 结论 |
|------|---------|------|------|
| Metal（macOS） | **0**（系统框架） | macOS | 已采用（ADR 0002） |
| D3D12（Windows） | **0**（系统 DLL） | Windows 10/11 | **推荐**，替代 ADR 0001 的 Vulkan 首选 |
| Vulkan + loader | loader ≈ 1–2 MB + ICD | Win/macOS（需 MoltenVK 5–8 MB） | 降为可选，仅在 D3D12 不可用时 |
| WebGPU（Dawn / wgpu-native） | **10–60 MB**（量级估计） | Win/mac/Linux + 未来自研渲染器 | **暂不引入** |

ADR 0001 选择 Vulkan 的理由是「一套 API 覆盖两平台」。在产物约束下，这个理由不再成立：
Metal + D3D12 两套原生实现虽然代码量更大，但**不给用户增加任何分发字节**，且都支持无窗口离屏。

### 2. EXR 支持改为可选，并计划内置替代

- 默认：`SBP_WITH_EXR=OFF` 的「lite」产物（564 KB），EXR 绑定会被记录但因不可解码而回退。
- 需要 DWA/DWAB：显式启用 OpenEXR（或系统安装），接受 +6.7 MB 或系统依赖。
- 计划（M2.6）：内置 tinyexr 覆盖 ZIP/ZIPS/PIZ（DCC 导出的绝大多数 EXR），仅 DWA 需要 OpenEXR，
  使「无依赖 + 支持多数 EXR」同时成立。

### 3. WebGPU 的定位

WebGPU 解决的是另外两个问题，而不是当前问题：

1. **一份代码跑三平台**——本项目只有 macOS/Windows 两个目标，且原生后端零成本。
2. **浏览器内运行**——那是**另一个产品形态**：WASM 网页版，零安装、可分享链接，
   但失去本地批量、侧车缓存、MCP 与文件系统访问。若要做，应作为独立构建目标，
   而不是替换桌面端渲染后端。

因此：**WebGPU 暂不引入**；若未来「自研 WebGPU 渲染器」进入集成阶段，按 ADR 0001 的预留方式
新增 `render.webgpu` 后端（`IRenderBackend` 已隔离），并以可选构建开关发布，不进默认产物。

### 4. 可选能力一律独立构件

Python 绑定（wheel）、MCP 服务器、基准工具都不进 CLI 产物：

| 构件 | 形态 | 是否进默认产物 |
|------|------|---------------|
| `sbp` CLI | 单文件 | 是 |
| `sbp` Python 模块 | 独立 wheel（含运行时） | 否 |
| `sbp-mcp` | 独立可执行文件 | 否 |
| 测试/基准 | 构建期目标 | 否 |

## 后果

正面：

- 交付物可做到「一个 564 KB 的文件 + 系统框架」，符合拷贝即用。
- 后端选型从此以「是否增加分发字节」为第一判据，避免为跨平台抽象付体积税。
- 体积问题定位清晰：想再瘦，只需处理 EXR。

负面：

- Windows 需要另写 D3D12 后端（≈ Metal 后端的 1.2 倍工作量），不能靠 Vulkan 一套代码覆盖。
- 两套原生后端意味着两份着色器源（MSL + HLSL），共享的参数块与槽位解析能缓解但不能消除。
- 精简版对 DWA EXR 无解，需要用户显式启用 OpenEXR。

## 复查触发条件

1. 需要 Linux 目标，或需要「一份代码三平台」→ 重新评估 Vulkan / WebGPU。
2. 需要浏览器内预览或分享链接 → 单独立项 WASM 构建，复用 `pbr` 与着色语义（不含 Metal 代码）。
3. 内置 tinyexr 落地后，EXR 不再是体积瓶颈 → 可把 EXR 重新设为默认。
4. 自研 WebGPU 渲染器进入主线 → 以可选后端接入，并重新测量 D3D12 与 WebGPU 的体积/性能比。

## 实施结果（2026-12-08，M2.6 已落地）

`SBP_WITH_EXR=ON` 不再等同于"必须装 OpenEXR"：解码改为两级，

1. **内置 tinyexr + miniz**（默认编译，无外部依赖）：NONE / RLE / ZIP / ZIPS / PIZ / PXR24；
2. **OpenEXR**（可选，找到即用）：仅当第一级失败时兜底，覆盖 DWAA/DWAB 等格式。

重新测量的产物（Apple M4，Release / MinSizeRel + strip）：

| 形态 | 体积 | 非系统 dylib | 能读的 EXR |
|------|------|-------------|-----------|
| `macos-lite`（`SBP_WITH_EXR=OFF`） | **683 KB** | 0 | NONE/RLE/ZIP/ZIPS/PIZ/PXR24 |
| `macos-release`（找到 OpenEXR） | 1.1 MB | 5 个，6.7 MB | 上述 + DWAA/DWAB |

代价与取舍：

- tinyexr + miniz 给单文件增加约 130 KB（其中 miniz 裁掉归档 API 后 ≈ 26 KB），仍在 800 KB 门禁内；
- 精简版从此能直接消费 DCC 导出的 ZIP 系 EXR，只有 DWA 素材需要完整版；
- 因此"复查触发条件 3"已满足：EXR 不再是分发瓶颈，`SBP_WITH_EXR` 保持默认 ON（有则更好，无则不阻塞）。
- 仍未覆盖：HTJ2K、multipart/deep EXR——遇到时由 OpenEXR 兜底或明确报错。
