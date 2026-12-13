# ShaderBallPreview Portable

Extract the whole ZIP before running it. The GUI, example textures, environment
maps, and presets are shipped together. No installer is required.

**Windows x64 (Windows 10/11):** Double-click `sbp-gui.exe`, or open PowerShell in
the extracted directory and run:

```powershell
.\sbp.exe version
.\sbp.exe render examples/plank_flooring_04 --no-cache --out preview.png
```

**macOS Apple Silicon (macOS 13+):** Open Terminal in the extracted directory:

```bash
./sbp-gui
./sbp render examples/plank_flooring_04 --no-cache --out preview.png
```

The macOS binaries are not Developer ID signed or notarized; macOS may block
them. Only approve opening a download you trust. The desktop editor requires a
graphical session and a compatible graphics device; the CLI can render on the
CPU (`--backend cpu`).

The example uses DWAA compression for its normal and roughness maps. Two
`texture-unreadable` warnings are expected with the bundled TinyEXR decoder.
The preview uses displacement for bump detail and the green channel of the ARM
texture for roughness. Build with OpenEXR to read DWAA/DWAB directly.

See the [project and usage documentation](https://github.com/DunHouGo/ShaderBallPreview)
for batch rendering and build instructions.
