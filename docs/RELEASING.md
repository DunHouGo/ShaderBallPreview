# 发布指南

## 确认版本和测试结果

1. 在[顶层 CMake 配置](../CMakeLists.txt)的 `project(ShaderBallPreview VERSION …)` 中设置版本号。配置阶段从[模板](../cmake/version.hpp.in)生成 `out/build/<预设名>/include/sbp/version.hpp`，CLI、侧车和 ZIP 都使用这个版本号。
2. 按[开发指南](../CONTRIBUTING.md)运行普通 Release 构建及 CTest。用 `sbp version --json` 核对 `version` 和 `git_sha`。切换提交后重新配置，以刷新构建时记录的短 SHA。
3. 同步更新 [Python 包元数据](../bindings/python/pyproject.toml)的 `version`。推送分支后，确认[持续集成](../.github/workflows/ci.yml)的 Windows 和 macOS 测试及 macOS 精简 CLI 体积检查通过。普通提交和 PR 不打包、不上传产物。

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

在通过 CI 的提交上创建并推送 `v主版本.次版本.修订号` 标签。以 `0.1.0` 为例，执行以下命令。

```bash
git tag -a v0.1.0 -m "ShaderBallPreview 0.1.0"
git push origin v0.1.0
```

[发布工作流](../.github/workflows/release.yml)先核对标签、CMake 和 Python 版本。两个平台的 ZIP 都通过解压渲染检查后，工作流自动创建 GitHub Release 并附上两个文件。无需预先创建 Release。

若构建因临时故障失败，可在 Actions 中重跑失败任务。中间产物保留两天，过期后需重跑全部任务。发布后在 **Assets** 中检查两个平台的 ZIP。
