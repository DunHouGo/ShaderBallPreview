# ADR 0005：Direct3D 12 计算后端（Windows）

- 状态：已接受（M2，Windows 补齐）
- 日期：2026-12-08
- 相关：`src/render/d3d12_backend.cpp`、`shaders/hlsl/pbr_preview.hlsl`、`cmake/EmbedHLSL.cmake`、ADR 0002、ADR 0003

## 背景

M2 只把 Metal 接上了 GPU，Windows 一直走 CPU 参考实现：512²/16spp 约 47 ms，批量出图的吞吐被 CPU 卡住。
ADR 0003 已把 Direct3D 12 定为 Windows 首选（系统 DLL，零分发字节），但代码里只有 `IRenderBackend`
抽象与 `backend_registry` 的预留位，实现一直未落地。

需求是「Windows 也能真跑 GPU，并且与 CPU 出图一致」——即不是加一条"差不多"的路径，而是加一条
**可用 PSNR 断言验证**的路径，否则后续调参无从判断回归来自哪里。

## 候选方案

| 方案 | 分发依赖 | 实现量 | 结论 |
|------|---------|--------|------|
| D3D12 计算 + 运行时 `D3DCompile` | 0（`d3d12.dll` / `dxgi.dll` / `d3dcompiler_47.dll` 系统自带） | 中 | **采用** |
| D3D12 计算 + 构建期 `fxc`/`dxc` 预编译 | 0 | 中，但要求构建机装 Windows SDK 才能编译 | 后续可选（接口已按单一入口设计） |
| Vulkan | loader + ICD | 高，且 macOS 需 MoltenVK | 按 ADR 0003 降为可选 |
| 复用 Metal 的 MSL 经翻译层 | 需要第三方翻译运行时 | 高 | 额外依赖，且参数块布局需要再验证 |

## 决策

新增 **Direct3D 12 计算后端**，与 Metal 后端镜像：`d3d12_backend_available()` + `make_d3d12_backend()`，
HLSL 内核由 `cmake/EmbedHLSL.cmake` 以相邻 raw string 字面量嵌入二进制，运行时用 `d3dcompiler_47` 编译成
`cs_5_0` 计算管线。

关键设计：

1. **同一份参数块**：`shaders/metal/pbr_params.h` 原样被 HLSL `#include`（脚本会剥掉 `#pragma` 行），
   336 字节的布局由 `static_assert` 与反射双重守住。MSL 与 HLSL 各自实现同一套着色数学，
   改参数块时两边同时受约束。
2. **参数走 StructuredBuffer 而非 cbuffer**：HLSL 常量缓冲里**标量数组每个元素占用一整个 16 字节寄存器**，
   `int slot_chan[8]` + `slot_flags[8]` 会把 336 字节膨胀到 992 字节，反射校验必然失败。
   `StructuredBuffer<SbpPbrParams>` 的元素是紧凑 C 布局，因此参数走 `register(t12)` + root SRV。
   代价是共享头不能被改成"cbuffer 友好"的形态（那会牵连无法在 Windows 验证的 MSL 路径）。
3. **纹理一律 `R32G32B32A32_FLOAT`**：与 CPU 的 `std::vector<float>` 采样逐位一致。
   若用 8/16 位格式，`linear` 采样与 sRGB 解码的中间精度差会把 PSNR 拉到 40 dB 以下的噪声区。
4. **输出走 `RWStructuredBuffer` + 扁平回读缓冲**：typed UAV 不能做 root descriptor（D3D12 明确拒绝），
   而纹理拷贝又不能录在 compute 命令列表上，所以命令列表与队列一律 `D3D12_COMMAND_LIST_TYPE_DIRECT`，
   目标资源用 BUFFER + `CopyBufferRegion` 回读。省掉两段中间管线，也让读回没有 row pitch。
5. **设备选择按显存降序**：跳过 `DXGI_ADAPTER_FLAG_SOFTWARE`（远程桌面虚拟适配器与 Basic Render Driver 会
   谎报支持），再用 `D3D12CreateDevice` 真正建设备来判定可用性——**不能**用 null-device 探测，
   真机上它对可用适配器返回的是 `S_FALSE` 而不是 `S_OK`。
6. **可验证性**：`sbp_gpu_tests` 断言 GPU 与 CPU 的 PSNR ≥ 45 dB（实测 99 dB，逐字节一致），
   开地板 ≥ 28 dB，同输入两次渲染字节相同，退化尺寸（1×1、3×5、17×2）像素数正确。
   `pipeline_test` 的 GPU 段从 Metal 专属改为平台通用，Windows 上跑同一组断言。

## 后果

正面：

- Windows 拿到真实 GPU 路径：RTX 4080 上 512²/16spp **5.0 ms**（CPU 47 ms，约 9.4×），
  1024²/64spp 16.8 ms；零额外分发字节。
- 与 CPU 的像素级一致性（无贴图场景逐字节相同）让"GPU 出图与参考实现不同"成为可被 CI 捕获的回归。
- `sbp backends` 现在按平台列出 `d3d12 / cpu`；`--backend d3d12` 与自动降级都走同一条注册表逻辑。

负面：

- 首次渲染要编译 HLSL（约几十毫秒），计入冷启动；后续复用管线。
- MSL 与 HLSL 是两份实现，改着色数学必须同步改两处；PSNR 断言是唯一的守门人。
- `gpu_ms` 目前是 submit→fence 的墙钟，未用 timestamp query（省掉 query heap 回读管线）；
  如需更细的 pass 拆分再引入。
- 隐式多线程：设备、队列与管线是进程级共享，提交由互斥量串行化（各实例自有分配器/命令列表/描述符堆）；
  批量 worker 数超过队列吞吐时收益递减。

## 复查触发条件

1. 批量吞吐受提交串行化限制 → 每线程独立队列（`D3D12_COMMAND_QUEUE_PRIORITY` 提升）或做多帧 in-flight。
2. 需要更细的性能归因 → 引入 timestamp query heap。
3. 构建机普遍装 Windows SDK 且希望去掉运行时编译 → 切 `dxc` 预编译，`init()` 单一入口已就位。
4. HLSL 与 MSL 的维护成本失控（改一处忘另一处）→ 考虑把着色数学收敛到共享的 `.h` 模板层。
