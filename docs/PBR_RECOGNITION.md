# PBR 命名规范与识别算法

> 适用范围：`profiles/*.json` 的编写者、`pbr.detect` 的实现者、素材库维护者。  
> 相关契约：`include/sbp/pbr/{material,profile,detector}.hpp`。

---

## 1. 规范角色与色彩空间

| 角色 | 语义 | 色彩空间 | MR 必备 | 备注 |
|------|------|---------|---------|------|
| `BaseColor` | 基础色（反照率） | sRGB | 是 | 金属材质中携带 F0 颜色 |
| `Metallic` | 金属度（0/1 为主） | Linear | 是（MR） | 可为标量回退，默认 0 |
| `Roughness` | 粗糙度 | Linear | 是 | 常见与 AO/Metallic 打包 |
| `Normal` | 切线空间法线 | Raw | 是 | 需记录 GL/DX 约定 |
| `Height` | 高度 / 置换 / 凹凸 | Raw | 否 | 预览仅作细节扰动，不做真实位移 |
| `AmbientOcclusion` | 环境光遮蔽 | Linear | 否 | 打包图中常为 R 通道 |
| `Emissive` | 自发光 | sRGB | 否 | 强度由材质参数缩放 |
| `Opacity` | 不透明度 / 遮罩 | Linear | 否 | 存在即启用 alpha 混合 |
| `Specular` | 镜面反射色（SG 模型） | Linear | 否 | 出现即可能为 SG 套图 |
| `Glossiness` | 光泽度（SG 模型） | Linear | 否 | 与 Roughness 互斥（`r = 1 - g`） |
| `Sheen` | 光泽/绒毛 | Linear | 否 | OpenPBR 扩展 |
| `Clearcoat` / `ClearcoatRoughness` | 清漆层 | Linear | 否 | OpenPBR 扩展 |
| `Anisotropy` | 各向异性 | Linear | 否 | OpenPBR 扩展 |
| `Transmission` | 透射 | Linear | 否 | OpenPBR 扩展 |
| `Ior` | 折射率 | Raw | 否 | 标量图，非色彩 |
| `Subsurface` | 次表面 | sRGB | 否 | 预览按薄壁近似 |

**色彩空间处理规则**：`Srgb` 走 sRGB→线性；`Linear` 直接使用并只做 8bit→float 归一化；`Raw` 表示数据图（法线、高度、IOR），除归一化外不得做任何曲线变换。三者的错误归一是最常见的"发灰/发亮"故障源，因此在侧车里显式落盘。

---

## 2. 主流 PBR 规范映射

| 概念 | glTF 2.0 | UE5 / Fab | Substance (MR) | OpenPBR |
|------|----------|-----------|----------------|---------|
| 基础色 | `baseColorTexture` (sRGB) | `BaseColor` / `BC` / `D` | `baseColor` | `base_color` |
| 金属度 | `metallicRoughnessTexture.B` | `ORM.B` / `M` | `metallic` | `base_metalness` |
| 粗糙度 | `metallicRoughnessTexture.G` | `ORM.G` / `R` | `roughness` | `base_roughness` |
| 法线 | `normalTexture` | `Normal` / `N` | `normal` | `geometry_normal` |
| AO | `occlusionTexture` | `ORM.R` / `AO` | `ao` | `geometry_ao` |
| 自发光 | `emissiveTexture` (sRGB) | `Emissive` / `E` | `emissive` | `emission_color` |
| 置换 | 无（扩展） | `Displacement` / `H` | `height` | `displacement` |

对预览生成器的结论：

1. 内部统一按 Metallic-Roughness 求值；`SpecularGlossiness` 套图在渲染期转换为 MR（`metallic≈0`，`roughness=1-gloss`）。
2. 打包图必须按**厂商声明的通道顺序**拆分，不能假设统一为 ORM；Megascans 存在 `RMA` 变体。
3. 预览不实现真实位移，`Height` 仅用于法线扰动与自阴影提示，故允许缺失。

---

## 3. 常见命名形态（一份表覆盖全部）

识别**不猜厂商**。早期版本按布局特征给素材打 `polyhaven` / `gsg` / `fab` 之类的标签，命中标签
才允许某条规则生效——结果是一种写法被"支持"、另一种写法静默掉队，而标签本身只是外观习惯。
现在只有一张与厂商无关的关键字表（`src/pbr/name_match.cpp`），下面这些写法走同一条代码路径、
得到完全一致的结果。

### 3.1 Substance / GSG 式（PascalCase 标记）

```
Concrete_Wall_BaseColor.png
Concrete_Wall_Roughness.png
Concrete_Wall_Normal.png          # 无约定标记 → 按 OpenGL 处理
Concrete_Wall_Height_16bit.exr
```

### 3.2 Poly Haven / ambientCG 式（`<asset>_<map>_<res>`）

```
textures/rock_boulder_02_diff_4k.jpg
textures/rock_boulder_02_nor_gl_4k.jpg
textures/rock_boulder_02_arm_4k.jpg     # R=AO, G=Rough, B=Metal
textures/rock_boulder_02_disp_4k.png
```

### 3.3 Fab / Megascans 式（UE 约定：前缀 + 单字母代码）

```
T_Rock_Moss_BC_4K.png
T_Rock_Moss_N_4K.png
T_Rock_Moss_ORM_4K.png
T_Rock_Moss_H_4K.exr
```

单字母代码只在**名字尾部**算数（允许后面跟分辨率/UDIM），所以你自己的素材叫
`Rock_N_4K.png` 也一样被识别。`T_` 前缀属于素材身份的一部分，**不**被剥掉：
`T_Rock` 与 `Rock` 会被当成两套不同素材——它们本来就是两个不同命名体系。

### 3.4 商城风（分隔符混用）

```
brick_wall_02-basecolor-2K.jpg
brick_wall_02-normal-2K.jpg
brick_wall_02-roughness-2K.jpg
brick_wall_02-ao-2K.jpg
```

### 3.5 中文命名

```
木纹_基础色_1k.jpg
木纹_法线_1k.exr
木纹_粗糙度_1k.exr
木纹_ARM_1k.jpg
```

表内支持的角色词：`基础色 / 底色 / 漫反射 / 颜色`、`法线`、`粗糙度 / 粗糙`、`金属度 / 金属`、
`高度 / 置换 / 凹凸`、`环境光遮蔽 / 遮蔽`、`自发光`、`透明度 / 遮罩`、`镜面 / 高光`、`光泽度`。
名字与路径全程按 UTF-8 处理（`include/sbp/core/paths.hpp`），Windows 上不会因为 ANSI 代码页乱码
而识别失败或打印成 `ľ��`。

## 4. 关键字表

`match_texture_name()` 用一张扁平表，每条记录是 `(关键字, 角色, 精度, 约定, 打包通道)`：

| 角色 | 关键字（节选） | 精度 |
|------|---------------|------|
| BaseColor | `basecolor` `basecolour` `albedo` `diffuse` `diff` `diffcol` `bc` | 1.0 |
| BaseColor | `color` `colour` `base` `col` | 0.78 |
| Metallic | `metallic` `metalness` `metal` `mtl` `f0` | 1.0 |
| Metallic | `met` | 0.78 |
| Roughness | `roughness` `rough` `rgh` | 1.0 |
| Glossiness | `glossiness` `gloss` `gls` | 1.0 |
| Specular | `specular` `speclevel` `reflection` `refl` | 1.0 |
| Specular | `spec` | 0.8 |
| Normal | `normal` `normalmap` `nrm` `norm` `nrml` | 1.0 |
| Normal | `nor_gl` / `nrm_gl` / `normalgl`（→ `opengl`）、`nor_dx` / `nrm_dx` / `normaldx`（→ `directx`） | 1.0 |
| Height | `height` `heightmap` `height16` `displacement` `disp` `disp16` `dsp` `bump` `bmp` `hgt` | 1.0 |
| AmbientOcclusion | `ambientocclusion` `ao` `occlusion` `mixedao` `cavity` | 1.0 |
| Emissive | `emissive` `emission` `emit` | 1.0 |
| Opacity | `opacity` `alphamask` `alpha` `cutout` `transparency` `mask` | 1.0 |
| Opacity | `op` | 0.75 |
| Sheen / Clearcoat / ClearcoatRoughness / Anisotropy / Transmission / Ior / Subsurface | 各自单字与复合词（`coat_roughness`、`sheen_roughness` 等） | 1.0 |
| 打包图 | `arm` `orm`（R=AO, G=Rough, B=Metal）、`rma`（R=Rough, G=Metal, B=AO）、`mrao` | 0.95 |
| 尾部代码 | `n` / `r` / `m` / `h`（仅名字尾部，可跟分辨率/UDIM） | 0.75 |

三条匹配规则：

1. **整 token 边界**：`wood_diffuse` 命中，`wood_diffraction` 不命中，`albedometer` 不命中。
2. **靠后的赢**：多关键字同时命中时，结束位置最靠后的胜出；同样靠后则取更长者。
   `wood_sheen_roughness` → Sheen（`sheenroughness` 比 `roughness` 长且同结尾），
   `wood_coat_roughness` → ClearcoatRoughness。
3. **尾部才生效**：单字母代码必须落在名字尾部（`T_Rock_Moss_N_4K` 成立，`n_wood_diffuse` 不成立）。

## 5. 识别算法

### 5.1 两层结构

```
文件条目
  │
  ├─ L0 前置过滤：扩展名白名单 + 魔数校验 + 隐藏文件排除 + 体积下限(>1 KB)
  │
  ├─ L1 关键字层（主路径，纯字符串，无 I/O）
  │    1. 归一化：抹平分隔符/大小写，逐字符记录归一化下标（origin[]）
  │    2. 扫整张表，按"靠后的赢 / 同位置取长"选最佳关键字
  │    3. 产出 role、打包通道、精度、法线约定、分辨率、UDIM、容器格式优先级
  │    4. 用 origin[] 还原残干（保留原大小写），丢弃命中词/分辨率/UDIM/噪声词
  │
  ├─ L2 规则层（仅 L1 未命中时）
  │    1. 按 profile.rules 优先级降序跑预编译正则（锚定，icase）
  │    2. 命中产出 role 与打包通道，evidence 记 `regex:<rule id>`，
  │       rule_source 记 profile id（侧车 `profile` 字段的唯一来源）
  │
  └─ L3 集合层
       1. 用"残干"聚类成套
       2. 套内按 分辨率 → 专用图优先 → 容器格式 → 精度 → 路径 选出主贴图
       3. 冲突消解与置信度合成
```

### 5.2 残干（residual stem）与聚类

```
stem      = "brick_wall_02-basecolor-2K"
drop map  = "brick_wall_02"        ← 聚类键 = (目录, lowercase(残干，去掉分隔符))
```

- 若残干为空（如 `BaseColor.png`），聚类键回退为整个 stem。
- 分辨率 token 出现在**任意位置**都会被摘除：`brick_2k_basecolor` 与 `brick_4k_basecolor`
  都归到 `brick`，不再按分辨率裂套。
- 尺寸后缀可以紧贴单词：`WoodDiffuse4K` 切成 `wood|diffuse|4k`，尺寸归入分辨率、
  词干照常取出。只有真正像尺寸的数字才切（`v2`、`02` 这类编号留在名字里），
  否则 `my.material.v2.diffuse` 会被拆成 `my_material_v` 这种没意义的残干。
- UDIM 瓦片（`1001`…`1100`）不是分辨率、也不是新素材，同样从残干里摘掉。
  `1024` 是尺寸、`1800` 是毫米尺寸，都不会被当成瓦片。
- 噪声词 `map / tex / texture / dx / gl / directx / opengl / tga` 不参与残干。
- **不跨子目录合并**：聚类键含父目录，`4k/` 与 `1k/` 下的同名套图各自成一套。
- 递归深度由 `DetectOptions::max_depth`（默认 3，CLI `--max-depth`）限制；超出部分报告
  `depth-truncated` / `depth-skipped: <dir>`，不会静默丢弃。

### 5.3 角色冲突消解

| 情形 | 处理 |
|------|------|
| 同角色多文件 | 排序后第一个为主：`分辨率↓ → 专用图优先于打包图 → 容器格式↓ → 精度↓ → 文件名↑`；其余保留为备选 |
| 同角色同分辨率、不同容器 | EXR(100) > TIFF(95) > HDR(90) > PNG(85) > TGA(80) > DDS(70) > JPG(60) > BMP(50) > KTX2(40) |
| 打包图与独立图并存（`arm` + `rough.exr`） | 独立图优先；打包图仍按通道绑定，供缺图时回退 |
| `Roughness` 与 `Glossiness` 同时存在 | 视为 SG 套图，模型切 `SpecularGlossiness`（`r = 1 - g`） |

`resolution-variant` 告警只在**同角色、同通道掩码、不同分辨率**时才出现，所以
`rough.exr` 与 `arm.jpg` 并存不会伪造一条分辨率告警：

```
warn: resolution-variant: BaseColor uses plank_4k_basecolor.png (4096px); alternates: plank_2k_basecolor.png (2048px)
```

### 5.4 置信度

单条绑定：

```
conf = specificity                    // 关键字层：来自表内精度（1.0 / 0.95 / 0.78 / 0.75）
conf = rule.weight * 0.85             // 规则层：回退命中一律打折
```

集合置信度：

```
coverage  = |已识别必备角色| / |必备角色|      // MR 必备 = {BaseColor, Normal, Roughness, Metallic}
set_conf  = (Σ w_i * c_i / Σ w_i) * (0.6 + 0.4 * coverage)
```

阈值：`≥0.85` 静默接受；`0.60–0.85` 接受 + `low-confidence-set`；`<0.60` 拒绝。

### 5.5 打包图展开

打包图在关键字表里就是一个条目（`arm` / `orm` / `rma` / `mrao`），命中后按表内顺序产出多个
`MapBinding`，共用同一 `path`，`channel_mask` 分别为 `0x1/0x2/0x4`：

| 打包名 | R | G | B |
|--------|----|----|----|
| `arm` / `orm` | AO | Roughness | Metallic |
| `rma` | Roughness | Metallic | AO |
| `mrao` | Metallic | Roughness | AO |

命中打包图时 `NameMatch.channel_mask` 是这些通道的并集（`arm` 为 `0x7`），
所以消费方既能按通道逐个绑定，也能一眼看出"这张文件只填了 RGB"。

解码期只解码一次纹理，着色时按掩码采样。`DetectOptions::split_packed_maps=false`
（CLI 无对应开关，SDK 可用）时打包图不展开，只作为单张绑定保留。

### 5.6 法线约定

- 关键字命中带约定的变体（`nor_gl` / `normalgl` …）→ `opengl`；`nor_dx` / `normaldx` … → `directx`。
- 约定写进 `MapBinding::evidence`（`token:norgl (opengl)`），渲染期由
  `looks_like_directx_normals()` 读取并决定是否翻转 G 通道——这条契约不能丢。
- 无标记的 `normal` 不写约定，按 OpenGL 处理。

## 6. 误判防线与已知陷阱

| 陷阱 | 例子 | 防线 |
|------|------|------|
| 子串误命中 | `abnormal_wall_base.png` 命中 `normal` | token 边界锚定（`^`/分隔符 + `$`），且 L1 只比对**完整 token** |
| 资产名含角色词 | `normal_map_tiles_02_diff_4k.jpg` | 只在尾部 3 个 token 内匹配，中段不参与 |
| 分辨率当版本号 | `brick_2048_albedo.png` | 先剥离尾部分辨率，再匹配；`2048` 在非尾部时不视为分辨率 |
| 非图片文件 | `Thumbs.db`、`.psd`、`_preview.jpg` | 扩展名白名单 + 魔数校验 + `preview/thumb` 前缀排除 |
| 单图散落被误聚 | 目录下 5 张无关图 | 必备角色缺失 → 置信度 < 0.6 → 不产出套 |
| 同名不同分辨率混套 | `_2k` 与 `_4k` 并存 | 分辨率作为套内属性（取最高并记录），不参与聚类键 |
| 同角色多格式 | `albedo.exr` + `albedo.png` | 容器格式优先级决定主图，其余留作备选 |
| 前缀差异不合并 | `T_Rock_BaseColor` 与 `Rock_BaseColor` | 残干不同（`T_Rock` vs `Rock`），各自成套：`T_` 是权重命名体系的一部分 |
| Unicode 路径 | 中文目录、空格、中文贴图名 | 标签全程 UTF-8（`path_utf8()`），I/O 走原生窄串；CI 含中文用例 |

---

## 7. 评测语料与指标

### 7.1 语料构成（200 套，`tests/data/annotations.json`）

| 类别 | 套数 | 说明 |
|------|------|------|
| PascalCase 式（Substance / GSG） | 50 | 含 10 套纯标量（仅 basecolor） |
| `<asset>_<map>_<res>` 式（Poly Haven） | 50 | 含 20 套 ARM 打包、10 套 nor_dx |
| UE 式（`T_` 前缀 + 单字母代码） | 50 | 含 15 套 ORM、5 套 RMA、10 套单字母代码 |
| 分隔符混用式（商城） | 50 | 含 10 套分隔符混用、5 套缺法线 |
| 中文命名 | 20 | 基础色/法线/粗糙度/ARM |
| 负样本 | 20 | 非贴图文件、损坏文件、无套结构的散图 |

语料只按**写法**分类，不按厂商分类——同一个匹配器必须同时通过全部五类。回归入口：
`tests/unit/match_test.cpp`（纯字符串，131 项）与 `tests/unit/detect_test.cpp`（真实目录）。

标注格式：

```json
{ "set": "polyhaven/rock_boulder_02",
  "profile": "generic",              // 关键字表命中，无需任何回退规则
  "expected": { "BaseColor": "textures/rock_boulder_02_diff_4k.jpg",
                "Roughness": "textures/rock_boulder_02_arm_4k.jpg#G",
                "Metallic":  "textures/rock_boulder_02_arm_4k.jpg#B",
                "AmbientOcclusion": "textures/rock_boulder_02_arm_4k.jpg#R",
                "Normal":    "textures/rock_boulder_02_nor_gl_4k.jpg" } }
```

### 7.2 指标定义

- **贴图级准确率** = 角色与路径（含通道）均正确的绑定数 / 标注绑定总数，目标 ≥ 95%。
- **套级准确率** = 全部标注角色均正确的套数 / 总套数，目标 ≥ 90%。
- **误报率** = 预测了但标注中不存在的绑定数 / 预测绑定总数，目标 ≤ 2%。
- **角色覆盖率** = 标注角色中被正确识别的比例，目标 ≥ 97%。
- **缓存有效性** = 侧车命中且未重识别的套数 / 侧车存在的套数，目标 100%。

### 7.3 回归方式

- `tools/eval_detection.py` 跑全量语料，输出混淆矩阵与逐套 diff。
- CI 在 PR 上跑 `--subset quick`（40 套，<2 s），夜间跑全量。
- 任一指标较基线下降 > 1 个百分点即失败，并要求在 PR 描述中给出原因。

---

## 7.4 格式支持边界（实现现状）

识别层与解码层解耦：`Detector` 只依据文件名与目录结构判定角色，**不依赖能否解码**。因此：

- EXR（含 Poly Haven 常用的 DWA 压缩）目前可被正确识别并写入侧车，但渲染阶段无法读取；
- 渲染器按 `maps` 顺序回退：角色主图不可读时改用打包图通道（如 `arm.G`），法线缺失时以置换图做凹凸推导，并在 `RenderStats.warnings` 中给出原因；
- 侧车保留原始绑定与 `colorspace`，接入 EXR 读取器后无需重新识别即可直接使用。

## 8. profile JSON 字段规范（回退规则）

> 只有在关键字表描述不了的布局下才需要写规则文件。`layout_hint`、`profile_bonus`、
> `map_tokens`、`aliases` 属于历史字段，仍被解析但**不参与匹配**：布局暗示不是血统，
> 早先让它们决定"这条规则能不能生效"正是误判的根源。

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `schema_version` | int | 是 | 当前为 1 |
| `id` | string | 是 | 唯一标识，`--profile` 取值 |
| `display_name` | string | 是 | 人类可读名 |
| `priority` | int | 是 | 多 profile 同分时的仲裁顺序 |
| `layout_hint` | string | 否 | 布局描述，命中时加 `profile_bonus` |
| `separator` | string | 否 | 参与切分的分隔符集合 |
| `profile_bonus` | float | 否 | 0–0.10，布局命中加分 |
| `split_packed_maps` | bool | 否 | 是否展开打包图 |
| `map_tokens` | string[] | 否 | 套名推导时剥离的 token |
| `rules[]` | object[] | 是 | `id/role/pattern/priority/weight/colorspace/anchors_stem/channel_mask/packed_channels/note` |
| `aliases` | string[] | 否 | 额外自由 token，用于 L1 模糊匹配 |

校验规则：`rules[].pattern` 必须能被 ECMAScript 正则编译且以 `$` 结尾（`anchors_stem=true`）；`role` 必须是规范角色枚举值；同一 profile 内 `id` 唯一。`Detector` 构造时统一校验，失败返回 `ParseError` 并指明规则 id。
