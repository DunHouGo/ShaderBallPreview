# 开发指南

从仓库根目录运行下列命令。只想运行现成的程序，可以直接看[便携包说明](docs/PORTABLE.md)和[使用手册](docs/USAGE.md)。

## 配置、编译与测试

需要 CMake 3.25+、Ninja 和支持 C++23 的编译器。仓库包含常用图像编解码库和 Dear ImGui，基础构建不需要另装 OpenEXR。

**Windows x64** 安装 Visual Studio 2022 或 Build Tools 的「使用 C++ 的桌面开发」工作负载和 Windows SDK。可使用 VS 的 C++ CMake 工具提供的 CMake 和 Ninja。在普通 PowerShell 或 CMD 中运行以下命令。

```powershell
.\tools\build-windows.bat
```

脚本会加载 x64 开发环境，依次配置、编译和测试，任一步失败就停止。已在 x64 开发者终端中时，可直接执行 `cmake --workflow --preset windows-msvc-release`。

若 `C1083` 同时报缺 `cmath` 和 `windows.h`，先用[构建脚本](tools/build-windows.bat)重试。Ninja 可以从 CMake 缓存找到 `cl.exe`，但仍需当前终端提供 `INCLUDE` 和 `LIB`。构建失败后单独执行 `ctest` 可能跑到旧程序。成功后可用 `.\out\build\windows-msvc-release\bin\sbp.exe version` 核对提交号。

**macOS** 需要 Xcode 命令行工具。可用 `brew install cmake ninja` 安装构建工具。

```bash
cmake --preset macos-release
cmake --build --preset macos-release --parallel
ctest --preset macos-release
./out/build/macos-release/bin/sbp backends
```

用 `cmake --list-presets=all` 查看[预设](CMakePresets.json)。Debug 配置使用 `windows-msvc-debug` 或 `macos-debug`，测试时用 `ctest --test-dir out/build/<预设名> --output-on-failure`。可执行文件位于对应的 `bin/` 子目录。切换生成器或工具链时，给 `-B` 指定新目录，之后用该目录执行 `cmake --build` 和 `ctest --test-dir`。

## 构建选项

用 `-D变量=值` 覆盖[顶层 CMake 配置](CMakeLists.txt)中的选项。下表列出普通 Release 预设的行为。

| 选项 | 行为 |
| --- | --- |
| `SBP_BUILD_CLI` / `SBP_BUILD_GUI` | 默认构建 `sbp` 和 `sbp-gui`。无桌面的机器可以关闭 GUI。 |
| `SBP_BUILD_TESTS` / `SBP_WERROR` | 启用 CTest，项目代码的编译警告视为错误。 |
| `SBP_ENABLE_D3D12` / `SBP_ENABLE_METAL` | Windows 启用 Direct3D 12，macOS 启用 Metal。CPU 参考实现始终可用。 |
| `SBP_WITH_EXR` | 默认查找 OpenEXR 3，找不到时仍有 TinyEXR。需要 DWAA/DWAB 时按[解码器安装说明](docs/USAGE.md#启用-exr)配置。 |
| `SBP_PACKAGE_PORTABLE` | 默认关闭。分发 CLI、编辑器和示例请用[便携包预设](docs/RELEASING.md#本地打包)。 |

`windows-msvc-lite` 和 `macos-lite` 只构建精简 CLI。Python 绑定与 MCP 服务目前仅有构建占位，未随发行版提供。

## 从代码定位问题

| 改动 | 代码入口 | 重点测试 |
| --- | --- | --- |
| 文件名、贴图角色、侧车缓存 | [识别器](src/pbr/detector.cpp)、[名称匹配](src/pbr/name_match.cpp)、[序列化](src/pbr/serializer.cpp) | `sbp_match`、`sbp_detect`、`sbp_pipeline` |
| 材质解码和后端 | [贴图选择](src/render/material_textures.cpp)、[CPU](src/render/cpu_backend.cpp)、[D3D12](src/render/d3d12_backend.cpp)、[Metal](src/render/metal_backend.mm) | `sbp_texture`、`sbp_pipeline`、`sbp_gpu` |
| 灯光、相机、预设 | [渲染参数](include/sbp/render/backend.hpp)、[预设](src/render/preset.cpp)、[共享着色参数](shaders/metal/pbr_params.h) | `sbp_settings`、`sbp_preset` |
| 批量处理和输出命名 | [批量任务](src/batch/batch.cpp)、[命名规则](src/render/output_name.cpp) | `sbp_batch`、`sbp_output_name` |
| 命令行与图形编辑器 | [C++ 接口](include/sbp/api.hpp)、[CLI](src/cli/main.cpp)、[Windows](src/gui/main_win32.cpp)、[macOS](src/gui/main.mm) | `sbp_smoke`、[示例](examples/README.md)与手动导出 |

## 验证一次改动

1. 在构建目录执行有针对性的测试。比如 `ctest --test-dir out/build/windows-msvc-release -R sbp_pipeline -V` 会打印实际选择的贴图和 PSNR。最后运行完整 CTest。
2. 修改渲染时，同时检查 [HLSL](shaders/hlsl/pbr_preview.hlsl) 和 [Metal](shaders/metal/pbr_preview.metal) 的表现。无可用 GPU 时可以跳过 GPU 对照，CPU 仍须通过[木地板基准图](tests/data/golden/cpu_plank_128_8.png)检查。基准使用 128×128、`--spp 8 --bg solid`，RGB PSNR 门槛为 40 dB。
3. 修改 EXR 读取时，分别验证 `-DSBP_WITH_EXR=OFF` 和 `-DSBP_WITH_EXR=ON -DCMAKE_REQUIRE_FIND_PACKAGE_OpenEXR=ON`。前者用置换图和 ARM 绿色通道，后者需要能读取两张 DWAA 贴图。使用不同的构建目录可以避免缓存选项相互影响。
4. 手工运行示例时用 `--no-cache`，将输出放到 `out/`。提交前用 `git diff --check` 和 `git status --short` 确认没有意外改动。拉取请求中注明测试平台、解码器和后端。画面变化时附上复现命令和对比图。

## 重新生成首页示例图

从仓库根目录运行以下命令。示例使用 Windows Release 的 TinyEXR 构建，由置换图提供凹凸，ARM 绿色通道提供粗糙度。两张 DWAA 贴图的读取警告符合预期。启用 OpenEXR 后会额外读取原始法线和专用粗糙度图，细节会略有差异。

```powershell
$bin = '.\out\build\windows-msvc-release\bin'
$sample = 'examples/plank_flooring_04'
$preset = 'examples/plank-detail.json'
& "$bin/sbp.exe" render $sample --no-cache --preset $preset --backend cpu --bg transparent --out docs/images/plank_flooring_04_transparent.png
& "$bin/sbp.exe" render $sample --no-cache --preset $preset --backend cpu --bg solid --out docs/images/plank_flooring_04_preview.png
& "$bin/sbp-gui.exe" --library $sample --preset $preset --capture docs/images/gui_editor_studio.png --capture-size 1344x900 --frames 80
```
