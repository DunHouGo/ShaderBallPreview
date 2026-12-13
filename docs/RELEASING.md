# 发布指南

## 确认版本和测试结果

1. 在[顶层 CMake 配置](../CMakeLists.txt)的 `project(ShaderBallPreview VERSION …)` 中设置版本号。配置阶段从[模板](../cmake/version.hpp.in)生成 `out/build/<预设名>/include/sbp/version.hpp`，CLI、侧车和 ZIP 都使用这个版本号。
2. 按[开发指南](../CONTRIBUTING.md)运行普通 Release 构建及 CTest。用 `sbp version --json` 核对 `version` 和 `git_sha`。切换提交后重新配置，以刷新构建时记录的短 SHA。
3. 确认[持续集成](../.github/workflows/ci.yml)的 Windows 和 macOS 测试、便携包检查与 macOS 精简 CLI 体积检查。macOS Release 要求安装 OpenEXR，macOS Debug 和 Windows Release 会验证仅使用 TinyEXR 时的回退。

## 本地打包

使用 CMake 3.25+ 和 Ninja，在仓库根目录运行匹配本机的命令。

| 平台 | 命令 | 输出到 `out/packages/` |
| --- | --- | --- |
| Windows x64，MSVC x64 开发者终端 | `cmake --workflow --preset windows-msvc-portable` | `ShaderBallPreview-<版本>-windows-x64.zip` |
| macOS 13+，Apple Silicon | `cmake --workflow --preset macos-portable` | `ShaderBallPreview-<版本>-macos-arm64.zip` |

这两个[工作流预设](../CMakePresets.json)依次运行配置、构建和 CPack。排查单步问题时可以拆开执行，例如在 Windows 上使用以下命令。

```powershell
cmake --preset windows-msvc-portable
cmake --build --preset windows-msvc-portable --parallel
cpack --preset windows-msvc-portable
```

便携构建使用 Release 配置，包含 CLI、GUI、木地板贴图、环境贴图、预设、许可和[随包说明](PORTABLE.md)。Windows 静态链接 MSVC 运行库。两个平台都关闭外部 OpenEXR 和测试目标，完整测试由普通构建负责。

## 检查 ZIP

[打包模块](../cmake/PackagePortable.cmake)会在复制最终 ZIP 前运行[解压检查](../cmake/VerifyPortable.cmake)。检查脚本从解压目录外调用包内 CLI，核对版本，按名称载入 `Studio soft`，指定随包环境贴图并在 CPU 上生成 128×128 PNG。看到 `Verified` 后再确认 CPack 成功退出。若检查失败，请先看本次日志，输出目录中可能还保留上次成功的 ZIP。

手动验收时，将 ZIP 解压到新目录，按包内 `START_HERE.md` 生成预览。在有图形设备的桌面上打开编辑器，确认能找到示例、切换预设并导出图片。macOS 包未经过 Developer ID 签名和公证。示例的两张 DWAA 贴图会触发预期的 `texture-unreadable` 警告，法线由置换图提供凹凸，粗糙度取自 ARM 绿色通道。

## 发布到 GitHub

1. 选择通过 CI 的提交，用与项目版本一致的标签创建 GitHub Release。例如 `0.0.1` 对应 `v0.0.1`，工作流也接受无 `v` 前缀的数字版本。
2. 在发布说明中标明支持的平台、解码限制与 macOS 签名情况。发布 Release 后，GitHub 的 `release.published` 事件触发[发布工作流](../.github/workflows/release.yml)。仅推送标签或保存草稿不会触发上传。
3. 每个平台都从发布提交重新构建并验证 ZIP。工作流用标签中的版本和平台名定位文件，版本不一致时该任务会失败。上传使用 GitHub 提供的令牌和 `contents: write` 权限。
4. 在 Release 的 **Assets** 确认两个平台的 ZIP 都已上传。若某个平台失败，可在 Actions 中查看原因并重跑失败的任务。上传命令带有 `--clobber`，重跑会替换同名资产。
