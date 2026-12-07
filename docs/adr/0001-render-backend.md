# ADR 0001：渲染后端采用 Vulkan 1.3 + MoltenVK

- 状态：部分被 ADR 0003 取代（Windows 首选改为 D3D12；Vulkan 降为可选项）
- 日期：2026-12-07
- 相关：`include/sbp/render/backend.hpp`、`docs/DEVELOPMENT_PLAN.md` §2.1

## 背景

本项目需要在 Windows 与 macOS 上把 PBR 贴图集渲染成材质球预览图，且批量场景下每套材质只产出一张离屏图像。约束条件：

1. 不引入窗口系统——批量与 MCP 场景没有 UI，不能依赖交换链。
2. 单图延迟预算 ≤ 120 ms（512²/64 spp），纯 CPU 路径达不到，必须 GPU。
3. 二进制与依赖要小，安装体验接近"解压即用"。
4. 未来可能接入自研 WebGPU 渲染器，后端必须可替换。

## 候选方案

| 方案 | 着色器语言 | 平台覆盖 | 依赖体积 | 离屏渲染复杂度 | 维护成本 |
|------|-----------|---------|---------|--------------|---------|
| Vulkan 1.3 + MoltenVK | GLSL→SPIR-V | Win + macOS | 中（约 5–8 MB 动态库） | 低（直接渲染到 `VkImage`） | 低（一套代码） |
| Metal + D3D12 原生 | MSL + HLSL | 各自平台 | 低 | 低 | 高（两套实现） |
| WebGPU / Dawn | WGSL | Win + macOS | 高（>30 MB） | 低 | 中 |
| OpenGL 4.1 + FBO | GLSL 410 | Win + macOS | 极低 | 极低 | 中（macOS 已废弃） |

## 决策

采用 **Vulkan 1.3 + MoltenVK** 作为主路径，并保留 `IRenderBackend` 抽象以便后续替换。

理由：

1. 单一 API、单一着色器源（GLSL 编译为 SPIR-V 并内嵌），一套代码覆盖两个平台，维护成本最低。
2. 离屏渲染只需 `VkImage + VkFramebuffer`，不创建 surface 与 swapchain，天然适配批量与服务器环境。
3. 时间戳查询（`vkCmdWriteTimestamp2`）是一等能力，性能基准可直接拿到 pass 级 GPU 数据。
4. MoltenVK 以动态库形式分发，体积可控，且可在构建期用 `-DSBP_ENABLE_VULKAN=OFF` 产出纯 CPU 精简版。

## 后果

正面：

- Win/macOS 行为一致，调试工具链（RenderDoc / Xcode Capture）都能用。
- 后续新增 `render.d3d12` 或 `render.metal` 时，只需实现同一接口，上层零改动。
- 批量场景无需任何窗口/显示服务器，容器与 CI 均可用。

负面：

- 需要自建 Vulkan 样板：设备选择、内存分配、同步、管线缓存。预计 M2 前 3 天用于骨架搭建。
- macOS 上 MoltenVK 与原生 Metal 存在少量精度差异，跨平台一致性以 PSNR ≥ 40 dB 为验收（见基准方案 §12）。
- macOS 发行需要 codesign 与 notarize 动态库；Windows 需要随包分发 `vulkan-1.dll` 的兜底说明（系统通常自带）。

## 复查触发条件

出现以下任一情况时重新评估本决策：

1. Apple 在后续系统版本中限制或移除 MoltenVK 可用路径。
2. 自研 WebGPU 渲染器进入集成阶段（届时新增 `render.webgpu` 后端，而非替换）。
3. 实测显示 MoltenVK 路径的单图延迟超过预算 1.5 倍，且原生 Metal 能显著改善。
