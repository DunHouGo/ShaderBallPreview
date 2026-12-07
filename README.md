# ShaderBallPreview

轻量级 PBR 材质球预览图生成器。扫描贴图库 → 识别 PBR 套图 → 渲染材质球 → 批量出图。

C++23 实现，覆盖 Windows 与 macOS；提供 CLI 与 macOS 图形编辑器（`sbp-gui`），规划中提供 Python 绑定与 MCP 接口。

| 纯色背景（默认） | 影棚地面（`--bg gradient --floor`） |
|---|---|
| ![纯色背景](docs/images/plank_flooring_04_preview.png) | ![影棚](docs/images/plank_flooring_04_studio.png) |

图形编辑器（拖动滑杆实时预览，松手 0.3 s 出全质量图）：

![GUI 编辑器](docs/images/gui_editor_studio.png)

---

## 状态

**M2 / M3 完成（macOS）**：识别、侧车缓存、单图/批量渲染、灯光与背景、EXR（含 DWA）与 TIFF 解码均已可用。
渲染默认走 **Metal GPU 后端**：512²/16spp **7.8 ms**、512²/64spp **17.9 ms**、1024²/32spp 19.1 ms；
无 GPU、非 macOS 或 `SBP_DISABLE_GPU=1` 时自动降级 CPU 并记录原因。批量 1000 套实测 96 图/s。
Windows 仅有 CPU 后端（D3D12 待接线）。

| 里程碑 | 内容 | 状态 |
|--------|------|------|
| M0 | 仓库骨架、构建、CI、API 契约 | ✅ 完成 |
| M1 | 识别内核 + `.pbr.json` 侧车 + `sbp detect` | ✅ 完成 |
| M2 | 渲染后端：CPU + Metal GPU + 灯光参数 | ✅ 完成（macOS；Windows GPU 待接线） |
| M2.1 | EXR 读取（内置 tinyexr + 可选 OpenEXR/DWA） | ✅ 完成 |
| M2.2 | 贴图格式（含 TIFF、EXR 写出） | ✅ 完成（KTX2 未覆盖） |
| M2.6 | 去掉 EXR 分发依赖（内置 tinyexr + miniz） | ✅ 完成（精简版 683 KB，0 依赖） |
| M2.7 | GUI 编辑器（Dear ImGui + Metal）：实时调光、套图切换、导出、预设 | ✅ 完成（macOS；独立 `sbp-gui`，约 2.0 MB） |
| M3 | 批量引擎 + 续跑 + `sbp batch` | ✅ 完成（1000 套 96 图/s，续跑 100% 跳过） |
| M4 | Python 绑定 + MCP 工具 | ⏳ 待做 |
| M5 | 基准测试与性能门禁 | ⏳ 待做 |
| M6 | 打包与 v0.1.0 发布 | ⏳ 待做 |

---

## 构建

前置：CMake ≥ 3.25、Ninja、C++23 编译器（AppleClang 15+ / MSVC 19.38+）。

```bash
cmake --preset macos-release          # 或 windows-msvc-release
cmake --build --preset macos-release
ctest --test-dir out/build/macos-release --output-on-failure
```

无 Ninja 时：

```bash
cmake -S . -B out/verify -DCMAKE_BUILD_TYPE=Release && cmake --build out/verify -j
```

### 产物体积

「轻量」按**最终产物**衡量：单文件、无额外运行时、拷贝即用。

| 形态 | 命令 | 体积 | 额外依赖 |
|------|------|------|---------|
| 精简版 | `cmake --preset macos-lite` | **683 KB**（strip 后） | 0 |
| 完整版 | `cmake --preset macos-release` | 1.1 MB | OpenEXR 系 5 个 dylib ≈ 6.7 MB（仅 DWA 需要） |
| 图形编辑器 | `macos-release` 附带 `sbp-gui` | 2.0 MB | 0（Dear ImGui 静态链接，Metal 为系统框架） |

Metal 是系统框架、MSL 内嵌在二进制里（≈15 KB），渲染后端本身不产生分发字节。
内置 tinyexr + miniz 覆盖了常见的 ZIP/ZIPS/PIZ EXR，所以精简版**能读 EXR 且无任何额外依赖**；
只有 DWAA/DWAB 才需要 OpenEXR。取舍见 [ADR 0003](docs/adr/0003-lightweight-artifact.md)。

### 构建开关

| 选项 | 默认 | 说明 |
|------|------|------|
| `SBP_BUILD_CLI` | ON | 生成 `sbp` 可执行体 |
| `SBP_BUILD_GUI` | macOS ON | 生成 `sbp-gui` 图形编辑器（lite 预设关闭） |
| `SBP_BUILD_TESTS` | ON | 冒烟测试 + 端到端管线测试 |
| `SBP_ENABLE_VULKAN` | OFF | Vulkan 后端（ADR 0003 后为可选路径，尚未接线） |
| `SBP_WITH_EXR` | ON | 找到 OpenEXR 时启用 DWA/DWAB 解码（ZIP 系由内置 tinyexr 负责） |
| `SBP_ENABLE_METAL` | ON（仅 Apple） | 构建 Metal 计算后端（运行时编译 MSL） |
| `SBP_BUILD_PYTHON` | OFF | pybind11 模块（M4） |
| `SBP_BUILD_MCP` | OFF | MCP stdio 服务器（M4） |
| `SBP_BUILD_BENCH` | OFF | 基准测试目标（M5） |
| `SBP_WERROR` | OFF | 警告即错误（CI 开启） |

预设：`macos-release`（完整）、`macos-lite`（精简：MinSizeRel + strip，无 OpenEXR/测试/绑定）、
`windows-msvc-release`、`windows-msvc-lite`、`bench`。M4 之前预设不启用 `SBP_BUILD_PYTHON/MCP`。

---

## 快速开始

```bash
# 1. 识别（首次运行写出侧车，约 20 ms；再次运行命中缓存，约 0.7 ms）
sbp detect examples/plank_flooring_04

# 2. 默认：纯色背景 + 无地面（材质目录/缩略图风格）
sbp render examples/plank_flooring_04 --out renders/plank.png --width 512 --spp 16

# 2b. 透明背景 PNG（alpha 通道，自动关闭地面）
sbp render examples/plank_flooring_04 --out renders/plank_alpha.png --bg transparent

# 2c. 指定背景色（按 sRGB 十六进制精确输出，不受曝光/色调映射影响）
sbp render examples/plank_flooring_04 --out renders/plank_white.png --bg-color F2F2F2

# 2d. 影棚风格：渐变背景 + 地面接触阴影
sbp render examples/plank_flooring_04 --out renders/plank_studio.png --bg gradient --floor

# 2e. HDR / 等距柱状环境贴图（仓库自带一张 CC0 影棚图）
sbp render examples/plank_flooring_04 --out renders/plank_hdr.png \
    --envmap assets/envmaps/studio_equirect.png --env-rotation 30 --spp 16

# 2f. 细粒度灯光：主光色/尺寸、补光色、轮廓强度、平坦环境
sbp render examples/plank_flooring_04 --out renders/plank_lit.png \
    --key-color FFF1D6 --key-size 12 --fill-color 9FB8FF --rim-intensity 1.8 --ambient 0.05

# 2g. 显式指定后端（CPU 可作为像素级参考）
sbp render examples/plank_flooring_04 --out renders/plank_cpu.png --backend cpu

# 3. 调整灯光：主光方位/仰角/强度、补光、环境旋转、曝光
sbp render examples/plank_flooring_04 --out renders/key2.png \
    --key-azimuth 120 --key-elevation 15 --key-intensity 3.0 \
    --fill-intensity 0.15 --env-rotation 30 --exposure 0.3

# 4. 批量
sbp batch examples --out renders/batch --width 512 --workers 4 --json

# 4b. 图形编辑器：拖动滑杆实时预览，可保存/应用预设、导出 PNG/EXR
sbp-gui --library examples/plank_flooring_04
#    离屏截图（布局回归，不弹窗）：sbp-gui --capture /tmp/ui.png --frames 150

# 5. 直接渲染已识别的配置（跳过重新识别）
sbp render examples/plank_flooring_04/textures/plank_flooring_04.pbr.json --out renders/cfg.png
```

完整参数见 [docs/USAGE.md](docs/USAGE.md)，可复现示例见 [examples/README.md](examples/README.md) 与 `examples/run_plank_flooring.sh`。

---

## 支持的命名方言

| profile | 典型形态 | 打包图 |
|---------|---------|--------|
| `gsg` | `Concrete_Wall_BaseColor.png` | 无 |
| `polyhaven` | `rock_boulder_02_diff_4k.jpg` | `arm`（R=AO,G=Rough,B=Metal） |
| `fab` | `T_Rock_Moss_BC_4K.png` | `orm` / `rma` |
| `polygon` | `brick_wall_02-basecolor-2K.jpg` | 无 |
| `generic` | 任意布局，仅尾 token 匹配 | 无 |

方言是数据而非代码：修改 `profiles/*.json` 即生效，无需重新编译。

---

## 目录

```
include/sbp/     公共头文件（唯一对外契约）
src/             实现：core / pbr / render / batch / mcp / cli
profiles/        命名方言规则（JSON）
third_party/     stb_image、stb_image_write、nlohmann/json（单头文件，无运行时依赖）
examples/        真实素材示例（Poly Haven, CC0）与可复现脚本
tests/           冒烟测试 + 端到端管线测试
bench/           微基准、端到端脚本、性能基线
docs/            开发计划、使用手册、识别规范、基准方案、ADR
```

---

## 图片格式

| 格式 | 支持 | 说明 |
|------|------|------|
| PNG | ✅ | 8/16-bit，含 16-bit 位移图 |
| JPEG | ✅ | 8-bit |
| EXR | ✅* | 任意压缩（ZIP/PIZ/**DWAA/DWAB**）、扫描线或 tiled、RGB(A) 或 Y 通道；需 OpenEXR |
| HDR | ✅ | Radiance RGBE，按线性浮点读取 |
| BMP / TGA / PSD / GIF | ✅ | 经 stb_image |
| TIFF | ❌ | 内置解码器不覆盖，建议转 PNG/EXR |

\* 通过 `-DSBP_WITH_EXR=ON`（默认）并在系统安装 OpenEXR 后启用：
`brew install openexr`、`vcpkg install openexr:x64-windows`、`apt install libopenexr-dev`。
无网络/无包管理器时可用 `tools/build_openexr.sh` 构建到 `out/deps/openexr`（仓库外，已被忽略）。

## 已知限制

1. **Vulkan 后端未接线**：macOS 已由 Metal 覆盖（默认路径）；Windows 目前只有 CPU 后端，Vulkan 计划见 ADR 0001。显式 `--backend vulkan` 会返回 `GpuUnavailable`。
2. **地面默认关闭**：纯色/透明背景才是产出默认值；`--floor` 显式开启影棚地面与接触阴影（成本约 3 倍，见 `docs/USAGE.md` 性能表）。
2. **预览而非最终质量**：解析式单次散射着色（GGX 直射 + 程序化影棚 IBL），不是路径追踪；用于快速看材质，不用于出大图。
3. **法线与置换叠加**：法线图提供细部纹理方向，置换图提供大尺度沟槽；两者同时生效（`--normal-strength` / `--height-strength` 可分别关闭）。

---

## 文档

- [开发计划](docs/DEVELOPMENT_PLAN.md) — 范围、模块划分、里程碑、验收标准、性能预算
- [使用手册](docs/USAGE.md) — 命令、灯光参数、配置与批量的完整参考
- [PBR 命名与识别算法](docs/PBR_RECOGNITION.md) — 角色映射、别名表、置信度、语料指标
- [性能基准方案](docs/BENCHMARK_PLAN.md) — 场景矩阵、度量方法、门禁与对照实验
- [ADR 0001：渲染后端](docs/adr/0001-render-backend.md)
- [ADR 0002：Metal 后端](docs/adr/0002-metal-backend.md)
- [ADR 0003：轻量产物的技术栈取舍](docs/adr/0003-lightweight-artifact.md)

---

## 许可

MIT（待补 `LICENSE` 文件）。`examples/plank_flooring_04` 素材来自 Poly Haven，CC0。
