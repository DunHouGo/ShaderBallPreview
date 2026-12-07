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

## 3. 四类方言的命名解剖

### 3.1 gsg（Greyscale Gorilla Texture Kit 风格）

```
Concrete_Wall_BaseColor.png
Concrete_Wall_Roughness.png
Concrete_Wall_Metallic.png
Concrete_Wall_Normal.png          # 默认 OpenGL
Concrete_Wall_Height_16bit.exr
Concrete_Wall_AO.png
```
特征：PascalCase 标记、下划线分隔、无分辨率段、置换常为 16-bit EXR。
套名推导：去掉末尾 `<Map>` 标记 → `Concrete_Wall`。

### 3.2 polyhaven（Poly Haven / ambientCG 风格）

```
textures/rock_boulder_02_diff_4k.jpg
textures/rock_boulder_02_nor_gl_4k.jpg
textures/rock_boulder_02_arm_4k.jpg
textures/rock_boulder_02_disp_4k.png
```
特征：全小写、`<asset>_<map>_<res>` 三段式、`arm` 为打包图（R=AO, G=Rough, B=Metal）、法线分 `nor_gl` / `nor_dx`。
套名推导：去掉末尾 `_<map>_<res>` → `rock_boulder_02`。分辨率 token 必须**先**剥离，否则同一材质的 2K/4K 会被裂成两套。

### 3.3 fab（Fab / Quixel Megascans，UE 约定）

```
T_Rock_Moss_BC_4K.png
T_Rock_Moss_N_4K.png
T_Rock_Moss_ORM_4K.png
T_Rock_Moss_H_4K.exr
# 亦存在长名变体
Rock_Moss_basecolor_2k.jpg
Rock_Moss_normal_2k.jpg
```
特征：`T_` 前缀 + 单字母/双字母代码 + 分辨率后缀；`ORM` 与 `RMA` 并存；法线为 DirectX。
套名推导：剥离 `T_` 前缀、末尾代码与分辨率 → `Rock_Moss`。

### 3.4 polygon（商城风格，分隔符混用）

```
brick_wall_02-basecolor-2K.jpg
brick_wall_02-normal-2K.jpg
brick_wall_02-roughness-2K.jpg
brick_wall_02-ao-2K.jpg
```
特征：`_` 与 `-` 混用、分辨率段可能缺失、地图名可能带 `gl/dx` 后缀。
套名推导：去掉末尾 `<map>[-_]<res>` → `brick_wall_02`。

> 说明：`polygon` 配置覆盖"分隔符混用 + 商城常见地图名"的一般形态。若实际素材库使用其他写法，直接修改 `profiles/polygon.json` 即可，无需重新编译（设计原则 P1）。

---

## 4. 别名表（L1 词法层的数据源）

| 角色 | 归一化 token |
|------|-------------|
| BaseColor | `basecolor` `base_color` `basecolour` `albedo` `diffuse` `diff` `color` `colour` `col` `bc` `d` |
| Metallic | `metallic` `metalness` `metal` `mtl` `m` |
| Roughness | `roughness` `rough` `rgh` `r` |
| Normal | `normal` `norm` `nrm` `nor` `n` `normalgl` `normaldx` |
| Height | `height` `displacement` `disp` `bump` `hgt` `h` |
| AmbientOcclusion | `ao` `ambientocclusion` `ambient_occlusion` `occlusion` `occ` `cavity` |
| Emissive | `emissive` `emission` `emit` `e` |
| Opacity | `opacity` `alpha` `mask` `masks` `cutout` |
| Specular | `specular` `spec` `refl` `reflection` |
| Glossiness | `glossiness` `gloss` `gls` |
| Clearcoat | `clearcoat` `coat` |
| Sheen | `sheen` |
| Anisotropy | `anisotropy` `aniso` |
| Transmission | `transmission` `translucency` `translucent` |
| Ior | `ior` `indexofrefraction` |
| Subsurface | `subsurface` `sss` |

**单字母别名（`d/n/r/m/e/h`）只能在"布局已确认"时生效**：必须同时满足 ① 同目录下存在 ≥2 个代码式文件 ② 文件名主干长度 ≥3 ③ profile 的 `layout_hint` 命中。否则一律降权至 0.4 以下，避免 `metal_crate_d.png` 被解读成 diffuse 之外的歧义。

---

## 5. 识别算法

### 5.1 三层结构

```
文件条目
  │
  ├─ L0 前置过滤：扩展名白名单 + 魔数校验 + 隐藏文件排除 + 体积下限(>1 KB)
  │
  ├─ L1 词法层（O(1)）
  │    1. 取文件名主干（去扩展名）
  │    2. 剥离尾部分辨率 token： (?:[_\-]?(?:1k|2k|4k|8k|16k|512|1024|2048|4096|8192))$
  │    3. 从尾部按分隔符切出 token，最多取 3 个，逐个与别名哈希表比对
  │    4. 命中即产出候选 (role, token, specificity)
  │
  ├─ L2 结构层（仅 L1 未命中或存在结构信号时）
  │    1. 按 profile.rules 优先级降序，对主干执行预编译正则（锚定 $）
  │    2. 单条正则 1 ms 超时保护（std::regex 不可中断，改用 token 预筛后再跑）
  │    3. 命中产出候选，并记录 rule id 作为 evidence
  │
  └─ L3 集合层
       1. 用"残干"聚类成套
       2. 跨文件投票：角色集合完整性、命名风格一致性、分辨率一致性
       3. 冲突消解与置信度合成
```

### 5.2 残干（residual stem）与聚类

```
stem      = "brick_wall_02-basecolor-2K"
strip res = "brick_wall_02-basecolor"
strip map = "brick_wall_02"        ← 聚类键 = (目录, lowercase(残干), 归一化分隔符)
```

- 若残干为空（如 `BaseColor.png`），聚类键回退为整个 stem。
- 同键文件组成候选集；是否成为 `MaterialSet` 只由置信度阈值决定（见 §5.4）。
  单文件套图（只有一张 BaseColor）会被接受，并带 `missing-normal` + `low-confidence-set`。
- **不跨子目录合并**：聚类键 = (父目录, 残干)。`4k/` 与 `1k/` 下的同名套图各自成一套，
  这样不会把 A 目录的 `wood` 与 B 目录的 `wood` 混成一套十几张贴图的怪物。
- 递归深度由 `DetectOptions::max_depth`（默认 3，CLI `--max-depth`）限制；超出部分在报告中
  给出 `depth-truncated` 与 `depth-skipped: <dir>`，不会静默丢弃。
- 分辨率 token 匹配大小写不敏感（`_4K` == `_4k`）。分词器会把"数字 + K"保留为单 token：
  否则 camelCase 切分会把 `4K` 切成 `4` + `K`，别名表（按 token 尾部查表）命中失败，
  一套图会被拆成每个文件一套，绝大多数随后被置信度拒掉。
- 正则兜底（L2）命中后同样要剥掉地图标记再取残干，与别名路径（L1）保持一致；
  否则残干里带着 `_BC_4K`，同一套图的每个文件都会得到不同的聚类键。

### 5.3 角色冲突消解

| 情形 | 处理 |
|------|------|
| 同角色命中多文件 | 保留置信度最高者；其余写入 `warnings: duplicate-role` 并保留路径 |
| `Roughness` 与 `Glossiness` 同时存在 | 视为 SG 套图，两者都保留，模型切 `SpecularGlossiness` |
| 打包图与独立图并存（`arm` + `rough`） | 独立图优先（信息更精确），打包图降级为备用 |
| `Height` 与 `Bump` 并存 | 保留 `Height`（16-bit 优先），`Bump` 记 warning |

### 5.4 置信度

单条绑定置信度：

```
conf = clamp(
          weight                                  // 规则权重，1.0 为锚定精确匹配
        * specificity                             // 精确 token 1.0 / 疑似单字母 0.6 / 结构推断 0.85
        + layout_bonus                            // profile.layout_hint 命中：0 ~ 0.10
        + consistency_bonus                       // 同组内该角色唯一且命名风格一致：0 ~ 0.08
        - ambiguity_penalty,                      // 每个竞争规则（分差 < 0.05）：-0.15
        0.0, 1.0)
```

集合置信度：

```
coverage     = |已识别必备角色| / |必备角色|          // MR 必备 = {BaseColor, Normal, Roughness, Metallic}
set_conf     = (Σ w_i * c_i / Σ w_i) * (0.6 + 0.4 * coverage)
```

阈值：`≥0.85` 静默接受；`0.60–0.85` 接受 + warning；`<0.60` 拒绝写侧车，进入报告待办。

### 5.5 打包图展开

```json
{ "role": "Roughness",
  "pattern": "(?i)(?:^|[_\\-])arm(?:_(?:1k|2k|4k|8k|16k))?$",
  "packed_channels": "R=AmbientOcclusion,G=Roughness,B=Metallic" }
```

命中后产出 3 条 `MapBinding`，共用同一 `path`，各自 `channel_mask` 为 `0x1/0x2/0x4`；解码期只解码一次纹理，着色时按掩码采样。`RMA` 变体通过 profile 覆盖或 `--packed-order rma` 命令行开关重排。

### 5.6 法线约定

- 文件名含 `_dx` / `_directx` / `normaldx` → `normal_convention = "directx"`，渲染前翻转 G 通道。
- 含 `_gl` / `_ogl` / `normalgl` 或无标记 → `"opengl"`。
- 无法判定且文件同组存在两种约定 → 保留高分者并 warning `normal-convention-ambiguous`。

---

## 6. 误判防线与已知陷阱

| 陷阱 | 例子 | 防线 |
|------|------|------|
| 子串误命中 | `abnormal_wall_base.png` 命中 `normal` | token 边界锚定（`^`/分隔符 + `$`），且 L1 只比对**完整 token** |
| 资产名含角色词 | `normal_map_tiles_02_diff_4k.jpg` | 只在尾部 3 个 token 内匹配，中段不参与 |
| 分辨率当版本号 | `brick_2048_albedo.png` | 先剥离尾部分辨率，再匹配；`2048` 在非尾部时不视为分辨率 |
| 非图片文件 | `Thumbs.db`、`.psd`、`_preview.jpg` | 扩展名白名单 + 魔数校验 + `preview/thumb` 前缀排除 |
| 单图散落被误聚 | 目录下 5 张无关图 | 必备角色缺失 → 置信度 < 0.6 → 不产出套 |
| 同名不同分辨率混套 | `_2k` 与 `_4k` 并存 | 分辨率作为套内属性（取最高并记录），不参与聚类键 |
| Unicode 路径 | 中文目录、空格 | `std::filesystem::path` 全程；CI 含中文路径用例 |

---

## 7. 评测语料与指标

### 7.1 语料构成（200 套，`tests/data/annotations.json`）

| 类别 | 套数 | 说明 |
|------|------|------|
| gsg | 50 | 含 10 套纯标量（仅 basecolor） |
| polyhaven | 50 | 含 20 套 ARM 打包、10 套 nor_dx |
| fab | 50 | 含 15 套 ORM、5 套 RMA、10 套单字母代码 |
| polygon | 50 | 含 10 套分隔符混用、5 套缺法线 |
| 负样本 | 20 | 非贴图文件、损坏文件、无套结构的散图 |

标注格式：

```json
{ "set": "polyhaven/rock_boulder_02",
  "profile": "polyhaven",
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

## 8. profile JSON 字段规范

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
