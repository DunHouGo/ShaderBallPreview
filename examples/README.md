# 示例：plank_flooring_04

一套真实的 Poly Haven 木地板贴图（1K，CC0 授权），用于验证「命名识别 → 材质球预览」的完整链路。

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
sbp detect examples/plank_flooring_04
```

预期输出：

```
plank_flooring_04  [polyhaven]  conf=1.00  MetallicRoughness
    BaseColor          plank_flooring_04_diff_1k.jpg   Srgb    1.00  alias:diff
    Metallic           plank_flooring_04_arm_1k.jpg    Linear  0.95  alias:arm
    Roughness          plank_flooring_04_rough_1k.exr  Linear  1.00  alias:rough
    Roughness          plank_flooring_04_arm_1k.jpg    Linear  0.95  alias:arm
    Normal             plank_flooring_04_nor_gl_1k.exr Raw     1.00  alias:norgl
    Height             plank_flooring_04_disp_1k.png   Raw     1.00  alias:disp
    AmbientOcclusion   plank_flooring_04_ao_1k.jpg     Linear  1.00  alias:ao
    AmbientOcclusion   plank_flooring_04_arm_1k.jpg    Linear  0.95  alias:arm

1 set(s) from 6 file(s); sidecar hits=0, 20.04 ms
```

说明：

- 分辨率 token（`1k`）在匹配前已被剥离，因此 `diff_1k` 与 `diff_4k` 会归入同一套，不会裂成两套。
- `arm` 命中打包图规则，展开为 AO / Roughness / Metallic 三条通道绑定（R/G/B）。
- 同一角色同时存在专用图与打包图时，专用图排在前（`rough.exr` 优先于 `arm.G`），渲染器按顺序取第一个可读的贴图。
- 第一次运行写出 `textures/plank_flooring_04.pbr.json`；再次运行命中侧车，耗时从约 20 ms 降到约 0.7 ms。

## 2. 渲染与背景

```bash
# 默认：纯色背景（#17191D）+ 无地面，适合材质目录/缩略图
sbp render examples/plank_flooring_04 --out examples/out/default.png --spp 16

# 透明背景（alpha PNG，自动关闭地面）
sbp render examples/plank_flooring_04 --out examples/out/transparent.png --bg transparent

# 白色纯色背景（十六进制值精确输出）
sbp render examples/plank_flooring_04 --out examples/out/white.png --bg-color F2F2F2

# 影棚风格：渐变背景 + 地面接触阴影
sbp render examples/plank_flooring_04 --out examples/out/studio.png --bg gradient --floor

# 等距柱状环境贴图（仓库自带 CC0 影棚图），旋转 30°
sbp render examples/plank_flooring_04 --out examples/out/hdr.png \
    --envmap assets/envmaps/studio_equirect.png --env-rotation 30

# 直接渲染已识别的 JSON 配置，跳过重新识别
sbp render examples/plank_flooring_04/textures/plank_flooring_04.pbr.json \
    --out examples/out/from_config.png
```

输出尺寸默认 512×512、每像素 16 次超采样。Apple M4 上 512²/16spp：纯色背景 **≈ 6 ms**，
含地面 ≈ 18 ms（Metal 后端）；CPU 后端约 56 ms。

## 3. 灯光 / 环境参数

| 参数 | 默认 | 作用 |
|------|------|------|
| `--key-azimuth` | 40 | 主光方位角（度，0=+X，90=+Z） |
| `--key-elevation` | 35 | 主光仰角（度，-90..90） |
| `--key-intensity` | 1.5 | 主光强度（对应参考查看器的 lightIntensity，0..10） |
| `--fill-intensity` | 0.3 | 冷色补光强度（对应 ambientIntensity，0..2） |
| `--env-intensity` | 1.0 | 环境光（软箱）整体倍率 |
| `--env-rotation` | 0 | 环境与软箱绕 Y 轴旋转（度） |
| `--tiling` | 2 | UV 重复次数（参考查看器的 1x/2x/4x/8x） |
| `--exposure` | 0 | 曝光（档） |
| `--tonemap` | aces | aces / agx / reinhard / linear |
| `--bg` | gradient | gradient / solid / transparent |
| `--no-floor` | 关 | 去掉地面，仅保留材质球 |
| `--camera-yaw` / `--camera-pitch` / `--distance` | 0 / 9 / 1.0 | 相机环绕与取景 |

三种典型布光（`run_plank_flooring.sh` 会全部生成；如需地面请加 `--bg gradient --floor`）：

```bash
# 低照度：压暗主光、抬高曝光，看暗部材质表现
sbp render examples/plank_flooring_04 --out examples/out/lowkey.png \
    --key-intensity 0.15 --fill-intensity 0.05 --env-intensity 0.15 --exposure 1.2

# 硬侧光：主光压低、强度拉高，检查法线与置换细节
sbp render examples/plank_flooring_04 --out examples/out/hardlight.png \
    --key-azimuth 120 --key-elevation 12 --key-intensity 4.5 \
    --fill-intensity 0.05 --env-intensity 0.25 --tiling 1

# 透明背景 + 无地面：用于合成到文档/网页
sbp render examples/plank_flooring_04 --out examples/out/nobg.png \
    --bg transparent --no-floor
```

## 4. 批量

```bash
# 扫描整个素材库并批量出图（每套一张，失败不中断）
sbp batch examples --out examples/out/batch --width 512 --spp 16 --workers 4

# 机器可读报告
sbp batch examples --out examples/out/batch --json
```

## 5. 本示例的解码情况

1. **EXR 已可解码**（构建时启用 OpenEXR，默认开启）：
   - `nor_gl_1k.exr`（DWAA，RGB half）→ 法线图，实测 R/G 均值 0.502、B 均值 0.999，起伏约 ±0.07（平板木材特征）
   - `rough_1k.exr`（DWAA，Y half）→ 粗糙度，范围 0.22–0.80
   
   两者现在直接参与着色；`disp_1k.png`（16-bit）继续提供大尺度沟槽，与法线**叠加**。
   未启用 OpenEXR 时会回退：Roughness ← `arm.G`，Normal ← 置换凹凸，并给出 `texture-unreadable` 警告。
2. **GPU**：macOS 默认走 Metal 计算后端（Apple Silicon 512²/16spp ≈ 6 ms，纯色背景），无需窗口；`--backend cpu` 可切到参考实现做像素对比。Windows 走 Direct3D 12 计算后端（512²/16spp ≈ 5 ms），同样可用 `--backend cpu` 做对照。
3. **地面**：默认关闭（纯色/透明背景才是产出默认值）；`--floor` 开启影棚地面与接触阴影，成本约 3 倍。
3. **法线约定**：`nor_gl` → `opengl`；若换成 `nor_dx`，侧车会记录 `directx`，渲染前自动翻转绿通道。

## 6. 素材来源

Poly Haven — `plank_flooring_04`（CC0）。仅用于功能验证与视觉回归，可自由分发。
