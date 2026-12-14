# ShaderBallPreview

[![CI](https://github.com/DunHouGo/ShaderBallPreview/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/DunHouGo/ShaderBallPreview/actions/workflows/ci.yml) [![MIT License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

简体中文 | [English](README.md)

把 PBR 贴图目录变成材质球预览图。用图形编辑器调整灯光、相机和材质响应，或用命令行给整个素材库生成缩略图。

[下载发行版](https://github.com/DunHouGo/ShaderBallPreview/releases) · [使用手册](docs/USAGE.md) · [示例素材](examples/README.md) · [参与开发](CONTRIBUTING.md) · [文档索引](docs/README.md)

| 透明背景，适合合成 | 纯色背景，适合素材目录 |
| --- | --- |
| ![透明背景的木地板材质球](docs/images/plank_flooring_04_transparent.png) | ![纯色背景的木地板材质球](docs/images/plank_flooring_04_preview.png) |

两张图使用同一套[木地板细节预设](examples/plank-detail.json)，只切换背景。预设加强了板缝的凹凸感，保留木纹和划痕。[查看复现命令](CONTRIBUTING.md#重新生成首页示例图)。

- 自动识别 Base Color、Normal、Roughness、Height 等角色，支持中文文件名、多个分辨率和 ARM / ORM / RMA 打包贴图。
- 支持环境贴图和 JSON 预设，可导出 PNG、JPEG、BMP、EXR 和无损 WebP。
- 批量渲染支持同名消歧、断点续跑和 JSON 报告。

![在图形编辑器中调整木地板材质的灯光和相机](docs/images/gui_editor_studio.png)

图形编辑器顶栏的「语言 / Language」菜单可切换「简体中文 / English」，切换后立即生效。首次启动时，界面按系统首选 UI 语言选择中文或英文（中文选中文，其他语言选英文）；之后会记住你的选择，并保存到用户预设目录的父级 `ui-language.txt`：Windows 为 `%APPDATA%\ShaderBallPreview\ui-language.txt`，macOS 为 `~/Library/Application Support/ShaderBallPreview/ui-language.txt`。此设置只影响图形界面，不改变 CLI 标志、预设或素材名称。

## 快速开始

在 [Releases](https://github.com/DunHouGo/ShaderBallPreview/releases) 的 **Assets** 中选择对应平台的便携包，完整解压。若暂时没有可用的 ZIP，可[从源码构建](#从源码构建)。

| 平台 | 下载文件名结尾 | 图形编辑器 | GPU 后端 |
| --- | --- | --- | --- |
| Windows 10/11 x64 | `windows-x64.zip` | 双击 `sbp-gui.exe` | Direct3D 12 |
| macOS 13+ Apple Silicon | `macos-arm64.zip` | 在解压目录执行 `./sbp-gui` | Metal |

编辑器需要图形设备和桌面会话。CLI 在 GPU 不可用时可回退到 CPU。macOS 便携包未做 Developer ID 签名和公证，系统可能拦截首次运行。详见[便携包说明](docs/PORTABLE.md)。

### 生成第一张预览图

在解压目录中打开终端。下面的命令用随包木地板素材生成 `preview.png`，`--no-cache` 让示例目录保持原样。

**Windows PowerShell**

```powershell
.\sbp.exe render examples/plank_flooring_04 --no-cache --out preview.png
```

**macOS**

```bash
./sbp render examples/plank_flooring_04 --no-cache --out preview.png
```

便携包内置 TinyEXR。示例中的法线和粗糙度图使用 DWAA 压缩，缺少 OpenEXR 时会提示 `texture-unreadable`，并改用置换图和 ARM 的绿色通道。要使用原始 DWAA/DWAB 贴图，请[启用 OpenEXR](docs/USAGE.md#启用-exr) 后从源码构建。

### 处理自己的素材库

下例假设 `sbp` 已在 `PATH` 中。在解压目录中可将它替换成 `./sbp` 或 `.\sbp.exe`。

```bash
sbp backends
sbp presets
sbp detect textures --no-cache --json
sbp render textures/wood --preset "Studio soft" --out wood.png
sbp batch textures --out renders --format webp --width 256 --height 256 --workers 4 --json
```

默认扫描会在贴图旁写入 `*.pbr.json` 识别缓存。批量渲染还会在输出旁写入 `*.sbp-owner`，续跑时用它核对图片归属。使用 `--no-skip` 可强制重新渲染。更多参数见 `sbp --help` 和[使用手册](docs/USAGE.md)。

## 从源码构建

需要 CMake 3.25+、Ninja 和支持 C++23 的编译器。先克隆仓库，以下命令都从仓库根目录执行。

```bash
git clone https://github.com/DunHouGo/ShaderBallPreview.git
cd ShaderBallPreview
```

**Windows x64** 安装 Visual Studio 2022 或 Build Tools 的「使用 C++ 的桌面开发」工作负载和 Windows SDK。可使用 VS 的 C++ CMake 工具提供的 CMake 和 Ninja。在普通 PowerShell 或 CMD 中运行以下命令。

```powershell
.\tools\build-windows.bat
```

脚本会加载 x64 开发环境，依次配置、编译和测试，任一步失败就停止。已在 x64 开发者终端中时，可直接执行 `cmake --workflow --preset windows-msvc-release`。

测试通过后，运行 `.\out\build\windows-msvc-release\bin\sbp-gui.exe --library examples/plank_flooring_04 --preset examples/plank-detail.json` 打开上图中的木地板示例。

**macOS** 安装 Xcode 命令行工具。使用 Homebrew 时可执行 `brew install cmake ninja`。

```bash
cmake --preset macos-release
cmake --build --preset macos-release
ctest --preset macos-release
./out/build/macos-release/bin/sbp-gui --library examples/plank_flooring_04
```

CLI 和编辑器位于 `out/build/<预设名>/bin/`。构建选项和项目结构见[开发指南](CONTRIBUTING.md)。

要生成与 GitHub Actions 相同的便携包，在 Windows x64 开发者终端执行 `cmake --workflow --preset windows-msvc-portable`，在 Apple Silicon 上执行 `cmake --workflow --preset macos-portable`。通过解压和示例渲染检查后，ZIP 位于 `out/packages/`。详见[发布指南](docs/RELEASING.md)。

## 许可

项目代码使用 [MIT 许可证](LICENSE)。木地板和摄影棚 HDRI 来自 Poly Haven，按 CC0 提供。第三方库、许可文本与素材来源见[第三方声明](THIRD_PARTY_NOTICES.md)。
