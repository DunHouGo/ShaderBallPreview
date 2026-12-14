# ShaderBallPreview

[![CI](https://github.com/DunHouGo/ShaderBallPreview/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/DunHouGo/ShaderBallPreview/actions/workflows/ci.yml) [![MIT License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

[简体中文](README.zh.md) | English

Turn a folder of PBR textures into shader-ball previews. Adjust lighting, the camera, and material response in the graphical editor, or generate thumbnails for an entire asset library from the command line.

[Download releases](https://github.com/DunHouGo/ShaderBallPreview/releases) · [Usage guide (Chinese)](docs/USAGE.md) · [Example assets (Chinese)](examples/README.md) · [Contributing guide (Chinese)](CONTRIBUTING.md) · [Documentation index (Chinese)](docs/README.md)

| Transparent background, ready for compositing | Solid background, ready for asset catalogs |
| --- | --- |
| ![Wood floor shader ball on a transparent background](docs/images/plank_flooring_04_transparent.png) | ![Wood floor shader ball on a solid background](docs/images/plank_flooring_04_preview.png) |

Both images use the same [wood-floor detail preset](examples/plank-detail.json); only the background changes. The preset emphasizes the grooves between planks while preserving the wood grain and scratches. [See how to reproduce the images in the Chinese contributing guide](CONTRIBUTING.md#重新生成首页示例图).

- Automatically detects Base Color, Normal, Roughness, Height, and other map roles; supports Unicode filenames, multiple resolutions, and packed ARM / ORM / RMA maps.
- Supports environment maps and JSON presets; exports PNG, JPEG, BMP, EXR, and lossless WebP.
- Batch rendering supports duplicate-name disambiguation, resumable runs, and JSON reports.

![Adjusting lighting and the camera for a wood-floor material in the English graphical editor](docs/images/gui_editor_studio_en.png)

In the graphical editor, use the **语言 / Language** menu in the top bar to switch between **简体中文 / English**; the change takes effect immediately. On first launch, the UI follows the system's preferred UI language (Chinese selects Chinese; all other languages select English). Your choice is remembered in `ui-language.txt` in the parent directory of the user presets folder: `%APPDATA%\ShaderBallPreview\ui-language.txt` on Windows or `~/Library/Application Support/ShaderBallPreview/ui-language.txt` on macOS. This setting affects only the GUI; it does not change CLI flags, presets, or asset names.

## Quick start

Choose the portable archive for your platform from **Assets** on [Releases](https://github.com/DunHouGo/ShaderBallPreview/releases), then extract the complete archive. If no ZIP is available yet, you can [build from source](#build-from-source).

| Platform | Download filename suffix | Graphical editor | GPU backend |
| --- | --- | --- | --- |
| Windows 10/11 x64 | `windows-x64.zip` | Double-click `sbp-gui.exe` | Direct3D 12 |
| macOS 13+ Apple Silicon | `macos-arm64.zip` | Run `./sbp-gui` from the extracted folder | Metal |

The editor requires a graphics device and a desktop session. The CLI can fall back to the CPU when no GPU is available. The macOS portable archive is not signed with a Developer ID or notarized, so macOS may block its first launch. See the [portable package notes](docs/PORTABLE.md).

### Render your first preview

Open a terminal in the extracted folder. This command renders the bundled wood-floor sample to `preview.png`; `--no-cache` leaves the example directory unchanged.

**Windows PowerShell**

```powershell
.\sbp.exe render examples/plank_flooring_04 --no-cache --out preview.png
```

**macOS**

```bash
./sbp render examples/plank_flooring_04 --no-cache --out preview.png
```

The portable package includes TinyEXR. The sample's normal and roughness maps use DWAA compression. Without OpenEXR, the CLI reports `texture-unreadable` and falls back to the height map and the green channel of the ARM map. To use the original DWAA/DWAB textures, [follow the Chinese guide to enabling OpenEXR](docs/USAGE.md#启用-exr) and build from source.

### Process your own asset library

The commands below assume `sbp` is on your `PATH`. From the extracted folder, replace it with `./sbp` or `./sbp.exe` as appropriate.

```bash
sbp backends
sbp presets
sbp detect textures --no-cache --json
sbp render textures/wood --preset "Studio soft" --out wood.png
sbp batch textures --out renders --format webp --width 256 --height 256 --workers 4 --json
```

By default, scanning writes `*.pbr.json` detection caches beside the textures. Batch rendering also writes `*.sbp-owner` beside its output and checks ownership when resuming. Use `--no-skip` to force a rerender. For more options, see `sbp --help` and the [usage guide (Chinese)](docs/USAGE.md).

## Build from source

Requires CMake 3.25+, Ninja, and a compiler with C++23 support. Clone the repository first; run all commands below from its root directory.

```bash
git clone https://github.com/DunHouGo/ShaderBallPreview.git
cd ShaderBallPreview
```

For **Windows x64**, install Visual Studio 2022 or Build Tools with the **Desktop development with C++** workload and the Windows SDK. You can use the CMake and Ninja bundled with Visual Studio's C++ CMake tools. Run this command from a regular PowerShell or CMD window:

```powershell
.\tools\build-windows.bat
```

The script loads the x64 developer environment, then configures, builds, and tests the project, stopping if any step fails. If you are already in an x64 developer terminal, you can run `cmake --workflow --preset windows-msvc-release` directly.

After the tests pass, run `.\out\build\windows-msvc-release\bin\sbp-gui.exe --library examples/plank_flooring_04 --preset examples/plank-detail.json` to open the wood-floor sample shown above.

For **macOS**, install the Xcode Command Line Tools. With Homebrew, you can install the build tools using `brew install cmake ninja`.

```bash
cmake --preset macos-release
cmake --build --preset macos-release
ctest --preset macos-release
./out/build/macos-release/bin/sbp-gui --library examples/plank_flooring_04
```

The CLI and editor are in `out/build/<preset-name>/bin/`. See the [development guide (Chinese)](CONTRIBUTING.md) for build options and project structure.

To create the portable archives used by GitHub Actions, run `cmake --workflow --preset windows-msvc-portable` in a Windows x64 developer terminal, or `cmake --workflow --preset macos-portable` on Apple Silicon. After the extraction and sample-render checks pass, the ZIP files are in `out/packages/`. See the [release guide (Chinese)](docs/RELEASING.md).

## License

The project code is licensed under the [MIT License](LICENSE). The wood-floor textures and studio HDRI are from Poly Haven and are provided under CC0. See the [third-party notices](THIRD_PARTY_NOTICES.md) for third-party library licenses and asset sources.
