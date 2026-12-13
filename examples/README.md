# 示例：plank_flooring_04

一套真实的 Poly Haven 木地板贴图（1K，CC0 授权），用于验证「命名识别 → 材质球预览」的完整链路。

下列目录树对应源码仓库。[便携包](../docs/PORTABLE.md)只包含其中六张贴图。首次运行可加 `--no-cache`，直接扫描贴图并保持示例目录不变。

```
examples/plank_flooring_04/
├── textures/
│   ├── plank_flooring_04_diff_1k.jpg    # BaseColor (sRGB)
│   ├── plank_flooring_04_nor_gl_1k.exr  # Normal (OpenGL, 16-bit)
│   ├── plank_flooring_04_rough_1k.exr   # Roughness (16-bit)
│   ├── plank_flooring_04_arm_1k.jpg     # 打包图: R=AO, G=Roughness, B=Metallic
│   ├── plank_flooring_04_ao_1k.jpg      # AO
│   ├── plank_flooring_04_disp_1k.png    # Height (16-bit)
│   └── plank_flooring_04.pbr.json       # 识别结果（侧车，随仓库提交）
├── plank_flooring_04_1k.gltf            # 原始资产附带，识别器会忽略
└── plank_flooring_04.bin
```

## 1. 识别

```bash
sbp detect examples/plank_flooring_04 --no-cache
```

预期输出：

```
plank_flooring_04  conf=1.00  MetallicRoughness
    BaseColor          plank_flooring_04_diff_1k.jpg   Srgb    1.00  keyword:diff
    Metallic           plank_flooring_04_arm_1k.jpg    Linear  0.95  keyword:arm
    Roughness          plank_flooring_04_rough_1k.exr  Linear  1.00  keyword:rough
    Roughness          plank_flooring_04_arm_1k.jpg    Linear  0.95  keyword:arm
    Normal             plank_flooring_04_nor_gl_1k.exr Raw     1.00  keyword:norgl
    Height             plank_flooring_04_disp_1k.png   Raw     1.00  keyword:disp
    AmbientOcclusion   plank_flooring_04_ao_1k.jpg     Linear  1.00  keyword:ao
    AmbientOcclusion   plank_flooring_04_arm_1k.jpg    Linear  0.95  keyword:arm

1 set(s) from 6 file(s); sidecar hits=0, 20.04 ms
```

说明：

- 分辨率 token（`1k`）在匹配前已被剥离，因此 `diff_1k` 与 `diff_4k` 会归入同一套，不会裂成两套。
- `arm` 命中打包图规则，展开为 AO / Roughness / Metallic 三条通道绑定（R/G/B）。
- 同一角色同时存在专用图与打包图时，专用图排在前（`rough.exr` 优先于 `arm.G`），渲染器按顺序取第一个可读的贴图。
- 去掉 `--no-cache` 后，程序会在需要时写出 `textures/plank_flooring_04.pbr.json`，后续扫描可以复用它。

## 2. 渲染与背景

```bash
# 默认：透明背景（alpha PNG），适合直接合成到目录/网页
sbp render examples/plank_flooring_04 --out examples/out/default.png --spp 16

# 纯色背景（默认 #181818），适合材质目录缩略图
sbp render examples/plank_flooring_04 --out examples/out/solid.png --bg solid

# 白色纯色背景（十六进制值精确输出）
sbp render examples/plank_flooring_04 --out examples/out/white.png --bg solid --bg-color F2F2F2

# 等距柱状环境贴图（仓库自带 CC0 影棚图），旋转 30°
sbp render examples/plank_flooring_04 --out examples/out/hdr.png \
    --envmap assets/envmaps/studio_equirect.png --env-rotation 30

# 直接渲染已识别的 JSON 配置，跳过重新识别
sbp render examples/plank_flooring_04/textures/plank_flooring_04.pbr.json \
    --out examples/out/from_config.png
```

输出尺寸默认 512×512、每像素 16 次超采样。Apple M4 上 512²/16spp（Metal 后端）**≈ 6 ms**；
Windows 上 RTX 4080（Direct3D 12 后端）**≈ 5 ms**；CPU 参考实现约 56 ms。

## 3. 灯光 / 环境参数

下面三条命令展示不同布光效果。各参数的默认值见[使用手册](../docs/USAGE.md#灯光)或 `sbp --help`。也可以在仓库中运行[示例脚本](run_plank_flooring.sh)生成一组对比图。

```bash
# 低照度：压暗主光、抬高曝光，看暗部材质表现
sbp render examples/plank_flooring_04 --out examples/out/lowkey.png \
    --key-intensity 0.15 --fill-intensity 0.05 --env-intensity 0.15 --exposure 1.2

# 硬侧光：主光压低、强度拉高，检查法线与置换细节
sbp render examples/plank_flooring_04 --out examples/out/hardlight.png \
    --key-azimuth 120 --key-elevation 12 --key-intensity 4.5 \
    --fill-intensity 0.05 --env-intensity 0.25 --tiling 1

# 纯色背景 + 低照度：暗部材质检查
sbp render examples/plank_flooring_04 --out examples/out/lowkey_solid.png \
    --bg solid --key-intensity 0.15 --exposure 1.2
```

## 4. 批量

```bash
# 扫描整个素材库并批量出图（每套一张，失败不中断）
sbp batch examples --out examples/out/batch --width 512 --spp 16 --workers 4

# 机器可读报告
sbp batch examples --out examples/out/batch --json
```

## 5. 本示例的解码情况

1. **EXR**。构建时找到并启用 [OpenEXR](../docs/USAGE.md#启用-exr) 后，以下两张图可直接参与着色。
   - `nor_gl_1k.exr`（DWAA，RGB half）→ 法线图，实测 R/G 均值 0.502、B 均值 0.999，起伏约 ±0.07（平板木材特征）
   - `rough_1k.exr`（DWAA，Y half）→ 粗糙度，范围 0.22–0.80

   `disp_1k.png`（16-bit）继续提供大尺度沟槽，与法线**叠加**。便携包仅使用 TinyEXR，遇到这两张图会给出 `texture-unreadable` 警告，并用 ARM 绿色通道提供粗糙度，用置换图生成凹凸。
2. **GPU**：macOS 默认走 Metal 计算后端（Apple Silicon 512²/16spp ≈ 6 ms，纯色背景），无需窗口；`--backend cpu` 可切到参考实现做像素对比。Windows 走 Direct3D 12 计算后端（512²/16spp ≈ 5 ms），同样可用 `--backend cpu` 做对照。

3. **法线约定**：`nor_gl` → `opengl`；若换成 `nor_dx`，侧车会记录 `directx`，渲染前自动翻转绿通道。

## 6. 素材来源

Poly Haven — `plank_flooring_04`（CC0）。仅用于功能验证与视觉回归，可自由分发。
