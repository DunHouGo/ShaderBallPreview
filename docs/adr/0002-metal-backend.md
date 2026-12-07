# ADR 0002：Metal 计算后端与运行时着色器编译

- 状态：已接受（M2）
- 日期：2026-12-08
- 相关：`src/render/metal_backend.mm`、`shaders/metal/pbr_preview.metal`、ADR 0001

## 背景

ADR 0001 选择的 Vulkan + MoltenVK 路径需要 Vulkan SDK 与 MoltenVK 运行时。当前开发机为 Apple Silicon（M4），
没有 Vulkan SDK；同时离线 Metal 工具链组件（`xcrun metal` / `metallib`）未安装，只有 Xcode 的框架头文件。

需求是「先做 M 系列芯片支持」：在这类机器上必须能真正跑上 GPU，而不是等 Vulkan 依赖就位。

## 候选方案

| 方案 | 离线编译 | 运行时依赖 | 实现量 | 结论 |
|------|---------|-----------|--------|------|
| Metal 计算 + 预编译 `.metallib`（构建期 `xcrun metal`） | 需要 Metal 工具链组件 | 无 | 中 | 工具链缺失时无法构建，淘汰 |
| Metal 计算 + 运行时 `newLibraryWithSource:` | 不需要 | 需要系统 Metal 编译器服务 | 中 | **采用** |
| Metal 渲染管线（draw call + MSAA） | 需要工具链 | 无 | 更高（管线状态、附件） | 不适合无窗口批量 |
| 等 Vulkan SDK 就位 | — | MoltenVK | 低 | 阻塞当前需求 |

## 决策

实现 **Metal 计算后端**，MSL 源码在构建期以原始字符串嵌入二进制，启动时用
`newLibraryWithSource:options:error:` 编译并创建 `MTLComputePipelineState`。

关键设计：

1. **计算而非光栅**：预览是逐像素解析着色，没有几何吞吐需求。一次 `dispatchThreads`
   完成 512×512，超采样在核内循环（与 CPU 后端逐项对齐），无需 drawable / 交换链。
2. **共享内存优先**：Apple Silicon 为统一内存，纹理与参数缓冲一律 `MTLStorageModeShared`，
   回读就是 `getBytes`，没有 blit 同步。macOS 27 已将 `MTLStorageModeManaged` 标记废弃，
   因此不再保留 Managed 分支。
3. **参数块布局**：`shaders/metal/pbr_params.h` 只使用 4 字节标量与数组（不用 `float3/float4`），
   使 MSL 与宿主 C++ 的结构体布局天然一致，避免手工对齐。
4. **槽位语义共享**：`resolve_material_textures()` 同时供 CPU 与 Metal 使用，
   保证「哪张贴图进哪个槽、打包图取哪个通道、是否翻转绿通道」只有一份实现。
5. **可验证性**：管线测试断言 Metal 与 CPU 的 PSNR ≥ 40 dB（实测 58.7 dB @96²，67 dB @512²），
   且同输入两次渲染字节一致。

## 后果

正面：

- 在无 Vulkan 依赖的 Apple Silicon 上立刻获得 GPU 路径：512²/16spp 从 ~110 ms 降到 24–33 ms。
- 构建链不依赖 Metal 离线工具链，`cmake && cmake --build` 即可；换机器不需要额外下载组件。
- 与 CPU 后端共享着色语义与槽位解析，回归由测试守住。

负面：

- 首次渲染需编译着色器（约 100 ms 量级），计入冷启动；后续渲染复用 pipeline。
- 若目标机既无 Metal 设备也无 Metal 编译器服务（极少见），必须回退 CPU；
  后端选择已支持该降级并在 `RenderStats` 中说明。
- 发布包若想避免运行时编译，可在有工具链的机器上预编译 `.metallib` 并走
  `newLibraryWithData:`；接口已预留（`init()` 单一入口），后续按需接入。

## 复查触发条件

1. 分发目标机器普遍缺少 Metal 编译器服务 → 改为预编译 `.metallib` 加载。
2. Vulkan/MoltenVK 后端落地后，若两者结果差异超出 PSNR 门禁 → 以 Metal 为 macOS 基准，
   Vulkan 作为 Windows 主路径。
3. 需要多 GPU 或色深 > 8-bit 输出时，重新评估目标纹理格式与存储模式。
