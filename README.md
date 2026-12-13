# ShaderBallPreview

把一堆 PBR 贴图变成一张能看的材质球预览图。

扫描贴图库 → 自动识别套图（BaseColor / Normal / ARM…）→ 渲染材质球 → 单张或批量出图，
另带一个 macOS 图形编辑器，可以边拖滑杆边看效果。

C++23 实现，产物是**单文件可执行体**：无安装器、无额外运行时、拷贝即用（详见 [ADR 0003](docs/adr/0003-lightweight-artifact.md)）。

| CLI 输出：透明底 | CLI 输出：纯色背景 |
|---|---|
| ![透明底](docs/images/plank_flooring_04_transparent.png) | ![纯色背景](docs/images/plank_flooring_04_preview.png) |

两张图使用同一套[木地板细节预设](examples/plank-detail.json)，只切换背景。预设加强了板缝的凹凸感，保留木纹和划痕。

Windows 图形编辑器（`sbp-gui`）使用同一预设。

![GUI 编辑器](docs/images/gui_editor_studio.png)

---

## 目录

1. [三分钟上手](#三分钟上手)
2. [编译](#编译)
3. [启动 GUI](#启动-gui)
4. [CLI 基本用法](#cli-基本用法)
5. [批量生成](#批量生成)
6. [支持的格式与命名形态](#支持的格式与命名形态)
7. [目录结构](#目录结构)
8. [常见问题](#常见问题)
9. [开发与测试](#开发与测试)
10. [文档与许可](#文档与许可)

---

## 三分钟上手

前提：macOS 13+，已装 Xcode 命令行工具（`xcode-select --install`）。

```bash
# 1. 编译（需要 CMake ≥ 3.25 与 Ninja，详见下一节）
cmake --preset macos-release
cmake --build --preset macos-release

# 2. 确认可执行体
./out/build/macos-release/bin/sbp version
./out/build/macos-release/bin/sbp backends        # 期望输出 metal / cpu（Windows: d3d12 / cpu）

# 3. 出一条预览图
./out/build/macos-release/bin/sbp render examples/plank_flooring_04 \
    --out renders/plank.png --width 512 --spp 16

# 4. 打开图形编辑器，边拖滑杆边看
./out/build/macos-release/bin/sbp-gui --library examples/plank_flooring_04
```

生成的图片与识别结果都在仓库内：`renders/plank.png`、`examples/plank_flooring_04/textures/*.pbr.json`。

---

## 编译

### 环境要求

| 依赖 | 版本 | 说明 |
|------|------|------|
| CMake | ≥ 3.25 | 预设文件用到 3.25 的 presets v6 语法 |
| Ninja | 任意近版 | 预设固定使用 Ninja 生成器 |
| 编译器 | AppleClang 15+ / MSVC 19.38+ | 需要 C++23 |
| OpenEXR | 可选 | 只有 DWAA/DWAB 压缩的 EXR 需要；ZIP 系由内置解码器负责 |
| Python 3 | 可选 | 只用于测试素材生成与批量压测脚本 |

安装 Ninja（任选其一）：

```bash
brew install ninja                       # Homebrew
python3 -m pip install --user ninja      # 没有 brew 时；装完把 ~/.local/bin 加进 PATH
```

### 两种产物

```bash
# 完整版：CLI + GUI，能找到 OpenEXR 就链接（DWA EXR 可用）
cmake --preset macos-release
cmake --build --preset macos-release
#   产物：out/build/macos-release/bin/sbp       约 1.1 MB
#         out/build/macos-release/bin/sbp-gui   约 2.0 MB

# 精简版：单文件、零外部依赖，用于分发
cmake --preset macos-lite
cmake --build --preset macos-lite
strip -x out/build/macos-lite/bin/sbp
#   产物：out/build/macos-lite/bin/sbp     约 683 KB，otool -L 中 0 个 @rpath
```

两者差别只在 **DWAA/DWAB 压缩的 EXR**：精简版读不了，遇到时该绑定给出 `texture-unreadable`
警告并回退（粗糙度取 `arm.G`、法线用置换图做凹凸）；ZIP/ZIPS/PIZ 等常见 EXR 两者都能读。

**Windows x64** 安装 Visual Studio 2022 或 Build Tools 的「使用 C++ 的桌面开发」工作负载和 Windows SDK。可使用 VS 的 C++ CMake 工具提供的 CMake 和 Ninja。在普通 PowerShell 或 CMD 中运行以下命令。

```powershell
.\tools\build-windows.bat
```

脚本会加载 x64 开发环境，依次配置、编译和测试，任一步失败就停止。已在 x64 开发者终端中时，可直接执行 `cmake --workflow --preset windows-msvc-release`。

测试通过后，运行 `.\out\build\windows-msvc-release\bin\sbp-gui.exe --library examples/plank_flooring_04 --preset examples/plank-detail.json` 打开上图中的木地板示例。

Direct3D 12 后端在运行时用 `d3dcompiler_47.dll`（系统自带）编译 `shaders/hlsl/` 的内核，不需要
Windows SDK 之外的运行时；设置 `SBP_ENABLE_D3D12=OFF` 可退回纯 CPU 构建。设
`SBP_D3D12_DEBUG=1` 会打开 D3D12 调试层，编译/同步问题会打印到调试输出。

没有 Ninja 时（不推荐，但可用来验证编译）：

```bash
cmake -S . -B out/verify -DCMAKE_BUILD_TYPE=Release -DSBP_WERROR=ON
cmake --build out/verify -j 8
```

### 打包成"拷走即用"的一包

```bash
./tools/package_macos.sh
```

产物在 `out/dist/ShaderBallPreview-<版本>-macos-<arch>/`：

```
sbp                      CLI（strip 后）
sbp-gui                  图形编辑器
lib/                     OpenEXR 闭包（路径已改写为 @executable_path/lib）
Samples/plank_flooring_04 示例素材
启动编辑器.command        双击打开 GUI
使用说明.txt
```

脚本会 copy → strip → 改写 `@rpath` → ad-hoc 重签名（Apple Silicon 必需），并跑三项自检：
`version`、单张渲染（检查 backend 与耗时）、GUI 离屏截图。同时用 `ditto` 生成同名 `.zip`。
整个目录可直接拷到另一台 Mac 上运行；若通过网络下载被 Gatekeeper 挡住，右键 → 打开，或
`xattr -dr com.apple.quarantine <目录>`。

### 构建开关

| 选项 | 默认 | 说明 |
|------|------|------|
| `SBP_BUILD_CLI` | ON | 生成 `sbp` |
| `SBP_BUILD_GUI` | macOS ON | 生成 `sbp-gui`（lite / bench 预设关闭） |
| `SBP_BUILD_TESTS` | ON | 单元与端到端测试 |
| `SBP_WITH_EXR` | ON | 找到 OpenEXR 时启用 DWA/DWAB 解码 |
| `SBP_ENABLE_METAL` | ON（仅 Apple） | Metal 计算后端 |
| `SBP_ENABLE_D3D12` | ON（仅 Windows） | Direct3D 12 计算后端（`d3dcompiler_47` 运行时编译 HLSL） |
| `SBP_ENABLE_VULKAN` | OFF | Vulkan 后端（按 ADR 0003 降为可选，尚未接线） |
| `SBP_WERROR` | OFF | 警告即错误（预设已开启） |
| `SBP_BUILD_PYTHON` / `SBP_BUILD_MCP` | OFF | M4 的 Python 绑定与 MCP 服务器，骨架未落地前预设不启用 |

预设有：`macos-release`、`macos-debug`、`macos-lite`、`windows-msvc-release`、`windows-msvc-debug`、
`windows-msvc-lite`、`bench`。

> Windows 走 Direct3D 12 计算后端（`--backend d3d12`），不需要额外运行时；`sbp-gui` 仍然只有 macOS 版本。

---

## 启动 GUI

```bash
./out/build/macos-release/bin/sbp-gui                       # 默认打开示例套图
./out/build/macos-release/bin/sbp-gui --library /path/libs  # 指定素材库根目录
./out/build/macos-release/bin/sbp-gui --backend cpu         # 强制 CPU 后端
./out/build/macos-release/bin/sbp-gui --preset "Studio soft" # 启动即套用预设
./out/build/macos-release/bin/sbp-gui --settings preset.json  # 启动即载入参数
```

> 目前还没有打包成 `.app`（M6 计划），所以从终端启动；窗口、菜单、取色器、保存面板都是原生 AppKit。

界面分三块：左侧参数区、右侧预览、底部状态行。

| 操作 | 效果 |
|------|------|
| 拖动滑杆 / 改颜色 | 每 16 ms 合并提交一次 **640px / 4spp 草稿**（约 60 次/秒），连续拖动也有实时反馈 |
| 停止操作约 0.3 s | 用当前宽高与 spp 自动出**全质量**图 |
| 切换套图 / 环境贴图 | 重新解码贴图后出图 |
| 状态行 | 后端、图像尺寸、实际采样数、单帧耗时；降级时显示原因 |

| 面板 | 内容 |
|------|------|
| 材质套图 | 目录输入、异步扫描（可取消、可排队）、按名称/目录筛选、选择目录、选择图片（或把文件夹/图片拖进窗口）、绑定明细（角色 / 文件 / 打包通道） |
| 灯光 | 主光方位、仰角、强度、尺寸、颜色；补光强度与颜色；轮廓光；平坦环境 |
| 环境 | 等距柱状 HDR/EXR 贴图、强度、绕 Y 旋转（留空 = 解析式影棚） |
| 背景与相机 | 透明/纯色、背景色、曝光、色调映射、相机方位/俯仰/距离/视野 |
| 材质响应 | UV 平铺、法线强度、置换强度 |
| 批量渲染 | 输出位置（集中目录 / 每套同目录）、格式、命名模板、渲染全部 N 套、导出当前套、进度与取消 |
| 预设（外观） | 三处来源的预设下拉、保存 / 应用 / 删除 / 导入 / 导出、同目录 `preset.json` 自动套用 |
| 输出与后端 | 宽、高、采样、Metal/CPU、导出 PNG / EXR |

批量预览默认命名 `{set_name}_preview{ext}`，可改成 `{set_name}_{profile}`、`{set_name}_thumbnail`
之类；模板支持 `{set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}`，命令行对应 `--beside`。
输出位置二选一：集中到一个目录，或写在每套图自己的目录里（`.pbr.json` 旁）。同名时按序号退让成
`wood_preview_2.png`，只有真撞名才加后缀。

预设把「全部可调参数 + 名称/描述/作者/时间」存成一个 JSON，可保存复用、导出给别人、或跟着贴图目录走：

| 作用域 | 位置 |
|--------|------|
| 内置 | `<可执行文件>/Presets/`（仓库里是 `presets/`） |
| 用户 | `~/Library/Application Support/ShaderBallPreview/presets/` |
| 材质目录 | 贴图目录里的 `preset.json` / `*.preset.json`（扫描时自动套用） |

```bash
sbp presets                                            # 列出可见预设
sbp render examples/plank_flooring_04 --preset "Catalogue flat" --out flat.png
sbp batch  examples --preset "Studio soft"             # 整批同一外观
```

`--preset` 只提供基准，命令行上出现的开关仍会覆盖它。文件格式与跨机器共享的细节见
[`docs/USAGE.md`](docs/USAGE.md) 的「预设」小节：`settings` 仍是同一套 `RenderSettings` schema，
外面只多一层 `preset` 元数据；旧的裸参数文档也能直接当预设读。

**离屏截图**（布局回归用，不弹窗、不需要屏幕录制权限）：

```bash
sbp-gui --capture /tmp/ui.png --frames 150
```

---

## CLI 基本用法

```bash
sbp detect <dir>        # 只识别，写 .pbr.json 侧车
sbp render <dir|json>   # 渲染单张
sbp batch <dir>         # 扫描 + 批量
sbp backends            # 列出可用后端
sbp version             # 版本与构建信息
```

`sbp --help` 有完整参数表。最常用的几组：

```bash
# 默认：透明底（alpha），可直接叠到任意底图
sbp render examples/plank_flooring_04 --out renders/a.png --width 512 --spp 16

# 目录/缩略图风格：纯色背景
sbp render examples/plank_flooring_04 --out renders/b.png --bg solid

# 指定背景色（按 sRGB 十六进制精确输出，不受曝光影响）
sbp render examples/plank_flooring_04 --out renders/d.png --bg solid --bg-color F2F2F2

# 用等距柱状 HDR 环境（仓库自带一张 CC0 影棚图）
sbp render examples/plank_flooring_04 --out renders/e.png \
    --envmap assets/envmaps/studio_equirect.png --env-rotation 30

# 细调灯光
sbp render examples/plank_flooring_04 --out renders/f.png \
    --key-azimuth 120 --key-elevation 15 --key-intensity 3.0 --key-size 8 \
    --fill-intensity 0.15 --rim-intensity 1.8 --ambient 0.05 --exposure 0.3

# 机器可读输出（含后端、耗时、降级原因）
sbp render examples/plank_flooring_04 --out renders/g.png --json

# 直接用已识别的配置渲染，跳过一次识别
sbp render examples/plank_flooring_04/textures/plank_flooring_04.pbr.json --out renders/h.png

# 整库出缩略图：每套一张 wood_preview.png，写在各自 .pbr.json 旁边
sbp batch examples --beside --width 256 --height 256 --spp 8
```

几个容易误解的点：

- **`--spp` 是目标值，实际按网格量化**：1/4/9/16/25/36/49/64，`--json` 里的 `stats.samples` 是真实值（`--spp 8` 实际 9 次）。
- **`cpu_ms + gpu_ms` 是墙钟总量**（含解码与上传），要看 GPU 计算时间请读 `stats.gpu_ms`。
- **背景只有透明与纯色两种**：默认透明底（带 alpha），`--bg solid` 才烘焙背景色；两种都给不了影子，材质球是独立的产品照。
- **扫描深度默认 3 层**：`vendor/category/material/textures/` 这种四层库结构会漏掉最深一层，
  报告里会有 `depth-truncated` 警告；`--max-depth 6` 一类的值可以放开。深度不够时**不会静默丢数据**。
- **分辨率后缀大小写不敏感**：`_4K` 与 `_4k` 等价，`-2K` 也一样；不要因为大小写不同就以为是两套命名。
- **侧车缓存**：首次识别会写 `<set>.pbr.json` 并记录贴图指纹；贴图变了自动重识别（约 0.7 ms → 20 ms 的差别）。加 `--no-cache` 可读而不写，`--refresh` 强制重识别。

---

## 批量生成

```bash
sbp batch <library> --out renders/batch --width 512 --spp 16 --workers 4 --json
```

| 参数 | 默认 | 说明 |
|------|------|------|
| `--workers` | `min(hw, 4)` | 每 worker 独立后端实例 |
| `--max-in-flight` | 2 | 同时准备中的材质数（显存/内存保护）；`0` = 跟随 workers |
| `--max-depth` | 3 | 内部 detect 的递归深度，`0..64` |
| `--no-skip` | 关 | 即使目标文件存在也重渲染 |
| `--stop-on-error` | 关 | 首个失败后停止调度，未开始的任务记为 `Cancelled` |

- 单套失败不影响其余；每次都保证"一套一条结果"，`--json` 里有逐项明细。
- **同名套图不会互相覆盖**：不同子目录都叫 `wood` 时，输出为 `wood_preview.png` 与
  `wood_preview_2.png`，并记一条 `name-collision` 警告。
- 续跑时先检查图片签名，再核对旁边的 `.sbp-owner` 记录中的材质归属和图片指纹。旧预览缺少记录，首次续跑会重渲。
- 实测（Apple M4）：1000 套 512²/16spp、4 worker，**10.4 s（96 图/s）**，峰值 RSS 43 MB；第二次运行 1000/1000 全跳过。
- 自己压测：`python3 tools/bench_batch.py --sets 1000 --keep`。

---

## 支持的格式与命名形态

| 读取 | 写出 |
|------|------|
| PNG（8/16-bit）、JPEG、BMP、TGA、PSD、GIF、HDR、TIFF、EXR | PNG、JPG、BMP、EXR |

- **EXR**：内置 tinyexr 覆盖 NONE/RLE/ZIP/ZIPS/PIZ/PXR24；DWAA/DWAB 需 OpenEXR（`brew install openexr`，重新配置即可）。
- **TIFF**：条带/瓦片、NONE/LZW/Deflate/PackBits、8/16-bit、float32、Predictor 2、灰度/RGB/调色板。
- 不支持：KTX2（识别阶段以 `not-an-image` 警告跳过）、CMYK/YCbCr 的 TIFF、JPEG-in-TIFF（渲染阶段返回明确错误，不会错解码）。

贴图识别是**厂商无关**的：一张表里的关键字决定角色，不猜素材来自哪家库。下面五种写法
得到完全一致的结果（同一套、同四个角色）：

| 写法 | 示例 | 打包图 |
|------|------|--------|
| Poly Haven / ambientCG | `rock_boulder_02_diff_4k.jpg` | `arm`（R=AO, G=Rough, B=Metal） |
| Substance / GSG | `Concrete_Wall_BaseColor.png` | 无 |
| Fab / Megascans（UE） | `T_Rock_Moss_BC_4K.png` | `orm` / `rma` |
| 短横线商城风 | `brick_wall_02-basecolor-2K.jpg` | 无 |
| 中文命名 | `木纹_基础色_1k.jpg`、`木纹_法线_1k.exr` | `arm` |

匹配规则：整 token 边界（`wood_diffuse` 命中、`wood_diffraction` 不命中）；多关键字同时命中时
"靠后的赢、同样靠后取更长"（`coat_roughness` 归 clearcoat 粗糙度而不是普通粗糙度）；
单字母代码 `n/r/m/h/bc` 只在名字尾部出现时才算数（`T_Rock_Moss_N_4K` 是法线）。
识别只有关键字表一层，不按厂商切换规则；侧车的 `profile` 字段恒为 `generic`，仅为兼容旧消费者保留。


分辨率 token（`1k/2k/4k/…`、`512…8192`、`1024px`）可以出现在文件名任意位置——`brick_2k_basecolor`
与 `brick_4k_basecolor` 会归到**同一套**（`brick`），不再按分辨率裂成两套。

同一角色存在多个分辨率时，取**最高分辨率**那张作为主贴图，其余保留为备选，并在告警里列出来：

```
warn: resolution-variant: BaseColor uses brick_4k_basecolor.png (4096px); alternates: brick_2k_basecolor.png (2048px) brick_1k_basecolor.png (1024px)
```

不同角色用不同分辨率（`normal` 只有 2k、`roughness` 只有 1k）同样正常，每个贴图按自身尺寸采样。
选择顺序是 `分辨率 → 专用图优先于打包图 → 容器格式（EXR > TIFF > PNG > TGA > JPG）→ 置信度 → 路径`，
因此结果与扫描顺序无关：`wood_albedo.exr` 与 `wood_albedo.png` 同时存在时用 EXR。

---

## 目录结构

```
include/sbp/       公共头文件（唯一对外契约：api.hpp、material、backend、settings_io…）
src/
  cli/             命令行入口
  gui/             图形编辑器（Dear ImGui + Metal，独立目标 sbp-gui，仅 macOS）
  core/            Result/日志/版本
  pbr/             识别（厂商无关关键字表）、侧车读写
  render/          CPU / Metal / Direct3D 12 后端、环境贴图、EXR/TIFF 解码、设置 JSON
  batch/           批量引擎
shaders/metal/     MSL 内核（构建期嵌入，运行时编译）
shaders/hlsl/      HLSL 计算内核（同一套参数块的 D3D12 实现）
third_party/       stb、nlohmann/json、tinyexr、miniz、Dear ImGui（均无运行时依赖）
assets/envmaps/    内置影棚环境贴图（CC0）
examples/          真实素材示例（Poly Haven, CC0）与可复现脚本
tests/             单元/端到端测试、TIFF/EXR 测试素材、golden 图
bench/             批量压测脚本与性能基线 JSON
docs/              开发计划、使用手册、识别规范、ADR、M2/M3 汇报
tools/             测试素材生成、批量压测、OpenEXR 构建脚本
```

---

## 常见问题

**Q：`cmake --preset` 报找不到 Ninja / `CMAKE_MAKE_PROGRAM`？**
装 Ninja 并确保在 `PATH` 里：`brew install ninja` 或 `python3 -m pip install --user ninja`（后者装到 `~/.local/bin`）。
不想装就用文末"没有 Ninja 时"的手工命令。

**Q：GUI 启动后没有窗口 / 立刻退出？**
从终端直接运行以看到 stderr。常见原因：机器不支持 Metal（`MTLCreateSystemDefaultDevice` 返回空），
或远程/无窗口会话。`sbp-gui --capture /tmp/ui.png` 可验证渲染管线是否可用（不需要可见窗口）。

**Q：界面中文变成问号或方块？**
中文字形在运行时从系统字体（PingFang / 冬青黑 / 华文黑）加载，系统缺中文字体时会自动回退英文标签。
若想确认字体是否加载成功，看启动时是否有异常输出。

**Q：EXR 贴图报 `texture-unreadable`？**
先看错误文本：DWAA/DWAB 需要 OpenEXR（`brew install openexr` 后重新 `cmake --preset`）；
TIFF 报错会说明具体不支持项（CMYK、分平面等），转成 PNG/EXR 即可。

**Q：球体表面"糊"、看不出法线细节？**
检查是否有 `texture-unreadable` 导致法线退化为置换凹凸；确认后可加大 `--normal-strength 2.0`。
若素材本身起伏很小（如平板木材 ±0.07），属于素材特征。

**Q：渲染很慢？**
macOS 默认走 Metal（512²/16spp 约 8 ms），Windows 默认走 Direct3D 12（同规格约 5 ms，CPU 约 47 ms）。若 `--json` 显示 `backend=cpu`，检查是否设置了
`SBP_DISABLE_GPU`、或看 `fallback_reason`。批量慢先看 `--max-in-flight`（默认 2 会限制并发，
Apple Silicon 上可设 `4` 或 `0`）与贴图分辨率。

**Q：批量跑到一半中断了，会重头再来吗？**
续跑会跳过完整且归属匹配的预览。缺失、损坏或无法确认归属的预览会重新渲染。

**Q：为什么第一次运行目录里多了一堆 `.pbr.json`？**
那是识别结果的侧车缓存，渲染时优先使用它。手工改过角色后建议删除 `fingerprints` 或加 `--refresh` 重新识别。

---

## 开发与测试

```bash
# 全量测试（当前 8 项：smoke / 管线 / 贴图格式 / 批量 / 设置 JSON / 预设 / 识别回归 / GPU 后端）
ctest --test-dir out/build/macos-release --output-on-failure

# 指定单项
./out/build/macos-release/tests/sbp_texture_tests      # TIFF/EXR 解码
./out/build/macos-release/tests/sbp_batch_tests        # 批量契约（含同名输出消歧）
./out/build/macos-release/tests/sbp_settings_tests     # 设置 JSON
./out/build/macos-release/tests/sbp_preset_tests       # 预设 schema / 作用域 / 名称清洗
./out/build/macos-release/tests/sbp_detect_tests       # 识别回归（4K 大小写 / 残干 / 深度）
./out/build/macos-release/tests/sbp_gpu_tests          # GPU 后端：枚举 / 布局契约 / 退化尺寸 / 与 CPU 的 PSNR

# GUI 布局回归（离屏渲染 UI 并保存 PNG）
sbp-gui --capture /tmp/ui.png --frames 150

# 重新生成 TIFF/EXR 测试素材（macOS 上的 sips 会额外产出 libtiff 交叉验证样本）
python3 tools/make_test_textures.py --out tests/data/tiff
```

代码约束（详见 `docs/DEVELOPMENT_PLAN.md`）：

- 模块依赖只允许向下：`cli/gui → api.hpp → batch/render → pbr → core`；
- `pbr.*` 不依赖 `render.*`；`render.*` 不依赖 `batch`；
- 公共契约只在 `include/sbp/`，GUI 与 MCP 都必须走 `api.hpp`，禁止平行实现；
- 所有错误携带 `ErrorCode` 与 `context`，跨模块不抛异常。

性能参考（Apple M4，`stats.gpu_ms` 中位数）：512²/16spp 7.8 ms、512²/64spp 17.9 ms、1024²/32spp 19.1 ms；
CPU 256²/32spp 约 28 ms；批量 1000 套 96 图/s。

---

## 文档与许可

- [使用手册](docs/USAGE.md) — 全部命令、灯光参数、GUI、格式与排错的完整参考
- [开发计划](docs/DEVELOPMENT_PLAN.md) — 范围、模块、里程碑、验收标准与预算
- [M2/M3 完成汇报](docs/M2_M3_REPORT.md) — 实测数据、验收对照与已知风险
- [PBR 命名与识别算法](docs/PBR_RECOGNITION.md)
- [性能基准方案](docs/BENCHMARK_PLAN.md)
- ADR：[0001 渲染后端](docs/adr/0001-render-backend.md)、[0002 Metal 后端](docs/adr/0002-metal-backend.md)、[0003 轻量产物取舍](docs/adr/0003-lightweight-artifact.md)、[0004 Rust 改写评估](docs/adr/0004-rust-rewrite-assessment.md)、[0005 Direct3D 12 后端](docs/adr/0005-d3d12-backend.md)

许可：MIT（仓库根 `LICENSE` 文件待补）。第三方库遵循各自许可（stb 公共领域、nlohmann/json MIT、tinyexr BSD-3、miniz MIT、Dear ImGui MIT）。
示例素材 `examples/plank_flooring_04` 来自 Poly Haven，CC0。
