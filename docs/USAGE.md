# 使用手册

已下载 ZIP 的用户可从[便携包说明](PORTABLE.md)开始。下文假定 `sbp` 已在 `PATH` 中。在解压目录中运行命令时，Windows PowerShell 用 `.\sbp.exe`，macOS 用 `./sbp`。

---

## 1. 构建

Windows 和 macOS 的工具链、命令及测试步骤见[开发指南](../CONTRIBUTING.md)。构建产物位于 `out/build/<预设名>/bin/`。

| 预设后缀 | 适用场景 | OpenEXR |
| --- | --- | --- |
| `-release` | CLI、图形编辑器和测试 | 安装了开发包且 CMake 找到时启用 |
| `-lite` | 只需要精简 CLI | 关闭 |
| `-portable` | [打包分发](RELEASING.md)，含 CLI、图形编辑器、素材和预设 | 关闭 |

所有构建都内置 TinyEXR。读取 DWAA/DWAB 贴图需要[启用 OpenEXR](#启用-exr)。分发动态链接 OpenEXR 的构建时，还需提供相应的运行库及许可文本。

---

## 2. 命令总览

```
sbp detect <dir>          扫描目录，识别材质套图并写出 <set>.pbr.json
sbp render <dir|json>     渲染单张材质球预览
sbp batch <dir>           扫描 + 批量渲染
sbp presets [dir]         列出内置 / 用户 / 材质目录三处的预设
sbp backends              列出可用渲染后端
sbp version               版本与构建信息
```

退出码：`0` 成功；`1` 参数错误；`2` 运行期错误（路径不存在、无可用套图、渲染失败）。

---

## 3. detect

| 选项 | 说明 |
|------|------|
| `--max-depth <n>` | 递归深度，`0..64`（默认 3；`0` = 只扫根目录） |
| `--refresh` | 忽略已有侧车，强制重新识别并覆盖 |
| `--no-cache` | 不读也不写侧车（纯内存识别，适合校验规则） |
| `--json` | 输出机器可读结果（sets / stats / warnings） |
| `--quiet` | 只打印套名与统计行 |

识别流程：

1. 递归扫描（`max_depth=3`，可用 `--max-depth` 调整），按扩展名白名单过滤，再做魔数校验（防止把改名的非图片当贴图）。
   超出深度的目录不会被静默丢弃：报告会给出 `depth-truncated` 与 `depth-skipped: <dir>`，
   `--json` 的 `stats.directories_depth_limited` 是计数。
2. 归一化名字（分隔符、大小写、`1k`/`2048px` 分辨率 token、UDIM、`T`/`map`/`gl` 等噪声 token 全部抹平）
   后查**厂商无关的关键字表**：整 token 边界匹配，多命中时"靠后的赢、同样靠后取更长"，单字母代码
   `n/r/m/h/bc` 只在名字尾部出现时生效。识别只有这一层，不按厂商切换规则。
3. 以"去掉地图标记后的残干"聚类成套；同一角色多文件时按 `分辨率 → 专用图优先于打包图 →
   容器格式（EXR > TIFF > PNG > TGA > JPG）→ 置信度 → 路径` 选出主贴图，打包图（ARM/ORM/RMA）
   按通道展开。聚类键含父目录，**不同子目录的同名套图各自成一套**。
4. 计算置信度：`≥ auto_accept_confidence(0.85)` 直接接受，`0.60–0.85` 接受并写 `low-confidence-set`，`<0.60` 拒绝。
   组内所有文件都未识别出角色时，报告 `unrecognized-group: <name> (<n> file(s) in <dir>)` 而不是静默消失。
5. 写侧车（原子 rename），内含每张贴图的 `size + mtime_ns + hash64`。

侧车命名：`<set-name>.pbr.json`，与贴图同目录。字段说明见 `docs/PBR_RECOGNITION.md` §8 与示例 `examples/plank_flooring_04/textures/plank_flooring_04.pbr.json`。

### 缓存语义

| 场景 | 行为 |
|------|------|
| 侧车存在且指纹全部匹配 | 命中，跳过重新识别（实测 0.7 ms/套） |
| 任一贴图 size/mtime 变化 | 视为过期，重新识别并覆盖侧车 |
| 侧车 `schema_version` 高于程序 | 返回 `Unsupported`，**不覆盖**原文件 |
| 程序异常中断 | 临时文件残留，原文件不受影响 |

---

## 4. render

`<dir|json>` 可以是套图目录，也可以直接指向已生成的 `.pbr.json`（跳过识别，完全按配置渲染）。

### 输出

| 选项 | 默认 | 说明 |
|------|------|------|
| `--out <path>` | `renders/<set>.png` | 可为文件或目录；显式文件名的扩展名决定格式（.png / .jpg / .exr / .bmp / .webp） |
| `--format <name>` | `png` | 生成文件名时的容器：`png` / `jpg` / `jpeg` / `exr` / `bmp` / `webp`（WebP 为无损编码，保留 alpha） |
| `--filename <pat>` | 见下 | 生成文件名的模板，可用 token 见下表 |
| `--tag <label>` | 空 | 往生成文件名里盖一个自定义标签 |
| `--git-sha` | 关 | 同时把当前构建的 git 短 SHA 盖进文件名 |
| `--tag-prefix` | 关 | 把标签放到材质名之前（默认放在之后） |
| `--width` / `--height` | 512 / 512 | 输出尺寸 |
| `--spp` | 16 | 目标采样数（1–64），内部按 `round(sqrt(spp))²` 网格抖动：8 实际为 9、30 实际为 25，`--json` 的 `stats.samples` 给出真实值 |
| `--preset <name｜file>` | 空 | 预设名或 JSON 路径；只作为基准，命令行上出现的其它开关仍覆盖它 |

默认模板：render 为 `{set_name}{ext}`，batch 为 `{set_name}_preview{ext}`。可用 token：

| token | 含义 |
|-------|------|
| `{set_name}` | 材质套名（CJK 目录名会转成平台原生编码） |
| `{profile}` | 历史 token，现恒为 `generic`（保留以兼容旧模板） |
| `{w}` / `{h}` | 渲染宽 / 高 |
| `{tag}` | `--tag` 的标签，未指定则为空 |
| `{git_sha}` | `--git-sha` 时的构建短 SHA，否则为空 |
| `{stamp}` | `{tag}` 与 `{git_sha}` 用 `-` 连接，都为空时为空 |
| `{ext}` | `--format` 对应的扩展名（含点） |

`--tag` / `--git-sha` 且未指定 `--filename` 时，会在 `{set_name}` 旁自动插入 `{stamp}`：后置为 `<set>_<stamp><ext>`，`--tag-prefix` 时为 `<stamp>_<set><ext>`。显式 `--out` 带扩展名时以该扩展名为准（模板不生效）。替换是一次性的，标签里出现 `{...}` 不会被二次展开；未知 token 原样保留。模板中没有扩展名时会自动补上 `--format` 的扩展名。

```bash
# 提交前后可指认：材质名 + 标签 + 构建 SHA，PNG
sbp render examples/plank_flooring_04 --tag before --git-sha --format png

# 同一个材质，提交后跑一遍，输出为 WebP 无损
sbp render examples/plank_flooring_04 --tag after --git-sha --format webp

# 完全自定义：前缀式、含尺寸
sbp render examples/plank_flooring_04 \
    --filename '{stamp}_{set_name}_{w}x{h}{ext}' \
    --tag review --git-sha --format jpg
```

### 灯光

| 选项 | 默认 | 对应参考查看器 |
|------|------|----------------|
| `--key-azimuth <deg>` | -15 | 主光方位角 |
| `--key-elevation <deg>` | 45 | 主光仰角 |
| `--key-intensity <f>` | 1.8 | 主光强度（0..10） |
| `--key-color <hex>` | FFFFFF | 主光色（按 sRGB 输入，内部转线性） |
| `--key-size <deg>` | 30 | 主光角半径，控制高光与阴影半影的宽度 |
| `--fill-intensity <f>` | 1.4 | 补光强度 |
| `--fill-color <hex>` | D7E3EC | 补光色 |
| `--rim-intensity <f>` | 0.4 | 轮廓软箱强度（仅解析式环境） |
| `--ambient <f>` | 0.35 | 平坦环境项，直接加到漫反射 |
| `--envmap <path>` | 空 | 等距柱状环境贴图（HDR/EXR/PNG），空则用解析式影棚 |
| `--env-intensity <f>` | 0 | 环境总倍率，指定 `--envmap` 时默认升为 1.0 |
| `--env-rotation <deg>` | 0 | 环境绕 Y 旋转（贴图与软箱同时旋转） |
| `--exposure <stops>` | 1.4 | 曝光，`2^stops` 乘子 |
| `--tonemap <name>` | agx | aces / agx / reinhard / linear |

### 光照模型：既不是面光源，也不是原生 HDR 管线

两层叠加，都是"预览级近似"：

```
L = GGX(N,V,L_key)  · keyColor  · keyIntensity   · shadow   // 方向光（delta），解析球体遮挡
  + GGX(N,V,L_fill) · fillColor · fillIntensity             // 冷色补光，无遮挡
  + irradiance(N)   · albedo · AO · envIntensity            // 环境漫反射
  + envSpecular(R, roughness) · F  · envIntensity           // 环境镜面
  + albedo · ambient                                       // 平坦环境（可选）
```

| 问题 | 现状 |
|------|------|
| 是面光源吗 | **不是**。主/补光是方向光（delta），没有对光源立体角做积分。`--key-size` 用「加宽粗糙度 + 加宽阴影半影」近似有限大小光源，高光与接触阴影会随之变软，但没有真实面光源的软阴影过渡 |
| 是 HDR 环境吗 | 两种模式：**解析式影棚**（竖直渐变 + 三个高斯软箱，纯函数，无贴图）或 **等距柱状贴图**（`--envmap`，支持 HDR/EXR/PNG）。贴图路径会在 CPU 上预滤波成 box 降采样的 mip 链 + 32×16 辐照度图，属近似预滤波，不是 GGX 卷积 |
| 有多次反弹/相互反射吗 | 没有。单次散射 + 环境近似 |
| 支持 MIS / 重要性采样吗 | 没有。解析光与环境的直接相加，不做多次采样 |

精度取舍：GPU 用 half 纹理与 `fastMath`，CPU 用 float 参考实现；两条路径一致性由测试守住（PSNR ≥ 35 dB，实测 41–63 dB）。

### 使用 HDR 环境

```bash
# 仓库自带一张 1024×512 的等距柱状影棚图（CC0，由 tools/make_studio_env.py 生成）
sbp render examples/plank_flooring_04 --envmap assets/envmaps/studio_equirect.png \
    --env-rotation 30 --spp 16

# 纯 IBL：关掉解析主光/补光，只让环境说话
sbp render examples/plank_flooring_04 --envmap my_studio.exr \
    --key-intensity 0 --fill-intensity 0 --env-intensity 1.6
```

贴图模式下 `--rim-intensity` 无效（软箱来自贴图本身）；`--key-*` 与 `--fill-*` 仍然叠加在环境之上，做"环境 + 补一盏主光"的混合布光。

### 材质与几何

| 选项 | 默认 | 说明 |
|------|------|------|
| `--tiling <f>` | 3.0 | UV 在球面上的重复次数 |
| `--normal-strength <f>` | 1.0 | 法线图强度，0 关闭 |
| `--height-strength <f>` | 0.15 | 置换图转凹凸的强度，与法线图叠加（0 关闭） |
| `--bg transparent｜solid` | transparent | 背景模式；默认输出透明底（alpha） |
| `--bg-color <hex>` | 181818 | 纯色背景，按 **sRGB 十六进制**精确输出 |

### 相机

| 选项 | 默认 |
|------|------|
| `--camera-yaw <deg>` | 0 |
| `--camera-pitch <deg>` | 8 |
| `--distance <f>` | 0.85 |
| `--fov <deg>` | 32 |

### 背景语义（重点）

背景属于**显示空间**，不经过曝光与色调映射：

| 模式 | 输出 |
|------|------|
| `transparent` | 背景像素 `RGBA = (0,0,0,0)`，球体边缘按覆盖率合成 alpha，可直接合成到任意底图 |
| `solid` | 每个背景像素等于 `--bg-color` 的十六进制值（如 `F2F2F2` → 242,242,242），`--exposure` 不影响背景 |

不存在"带地面"的第三模式：渲染器只产出独立产品照（球体 + 背景），没有地板、接触阴影或远景
淡出。需要环境感请在**灯光/环境**上做（`--envmap` + `--rim-intensity`），而不是加地面。

### 后端

| 选项 | 说明 |
|------|------|
| `--backend metal｜d3d12｜cpu` | 默认优先使用 macOS Metal 或 Windows Direct3D 12，GPU 不可用时自动回退到 CPU |
| `--json` | 输出含 `stats.backend / device / cpu_ms / gpu_ms / fell_back / fallback_reason / warnings` |

强制走 CPU（CI / 无显卡服务器）：

```bash
SBP_DISABLE_GPU=1 sbp render examples/plank_flooring_04 --out /tmp/cpu.png --json   # fell_back=true
```

显式 `--backend metal` 表示"必须 GPU"，此时不做降级；缺省选择才会降级。

macOS 默认走 **Metal 计算后端**：无窗口、无交换链，统一内存直接回读；MSL 在启动时编译并缓存 pipeline。
CPU 后端保留为参考实现与降级路径，两者共用同一套槽位解析与着色语义。

实测（Apple M4 走 Metal；Windows RTX 4080 走 Direct3D 12。`examples/plank_flooring_04`，
`--json` 的 `stats.gpu_ms` 中位数，6 次）：

| 场景 | Metal | CPU |
|------|-------|-----|
| 512² @16spp，纯色背景 | **7.8 ms** | 29 ms（墙钟，含贴图解码） |
| 512² @64spp | **17.9 ms**（M2 预算 120 ms） | — |
| 1024² @32spp | **19.1 ms** | — |
| Windows RTX 4080，512² @16spp（Direct3D 12） | **5.0 ms** | 47 ms |
| 进程冷启动（含着色器编译） | 0.18 s | — |
| 批量 1000 套 @512²/16spp，4 worker | 10.4 s（96 图/s） | — |

注意 `sbp render` 的 `cpu_ms + gpu_ms` 是墙钟总量（含解码与上传）；只看 GPU 计算时间请读 `--json` 的
`stats.gpu_ms`。

性能优化记录（M2 → M2.4，同一机器同一素材）：

| 措施 | 效果 |
|------|------|
| 纹理改用 `RGBA16Float`（半精度） | 纹理带宽减半，24–33 → 17–27 ms |
| 打包图复用一次采样（roughness/metallic 同源） | 每采样少一次双线性取样 |
| 背景快速路径（中心光线判定无交点即跳过整个采样循环） | 纯色背景 17 → 5.8 ms |
| 进程内共享 `MTLLibrary` / pipeline | 批量多 worker 只编译一次着色器 |

批量场景下每个 worker 各持一个后端实例；单套 ~60–90 ms 中，贴图解码（EXR/JPEG）与上传占主要部分。

CPU 与 Metal 的画面一致性：512² 全图 PSNR 67 dB，测试内 96² PSNR 58.7 dB；同输入多次渲染字节一致。

---

## 5. batch

```bash
sbp batch <library> --out renders/ --width 512 --spp 16 --workers 4

# 缩略图整库：每套一张 <套图名>_preview.png，写在自身 .pbr.json 旁边
sbp batch <library> --beside --filename "{set_name}_thumbnail{ext}" --width 256 --height 256
```

| 选项 | 默认 | 说明 |
|------|------|------|
| `--workers <n>` | `min(hw, 4)` | worker 线程数，每线程独立后端实例 |
| `--max-in-flight <n>` | 2 | 同时 prepare 的材质数（显存/内存保护）；`0` = 跟随 workers |
| `--max-depth <n>` | 3 | 传给内部 `detect` 的递归深度（`0..64`） |
| `--beside` | 关 | 不写 `--out`，把预览写到每套图自己的目录（`.pbr.json` 旁） |
| `--filename <pat>` | `{set_name}_preview{ext}` | 文件名模板，见下方 token 表；不带扩展名时自动补 `{ext}` |
| `--no-skip` | 关 | 即使目标文件已存在也重渲染 |
| `--stop-on-error` | 关 | 首个失败后停止调度；未开始的任务标记为 `Cancelled`，仍逐条出现在报告里 |

行为：

- 先 `detect` 一次，再按 `filename_pattern`（默认 `{set_name}_preview{ext}`）输出；`--format` 决定 `{ext}`（也支持 `.webp`）。
- **输出名冲突自动消歧**：不同子目录的同名套图（常见的 `wood`、`brick`）会输出为
  `wood_preview.png` 与 `wood_preview_2.png`，并在 `BatchReport.warnings` 记一条
  `name-collision`；序号被占满到 999 之后才退回套图 id 前 8 位。名字不冲突时输出路径与旧版
  完全一致。
- 单套失败只记录 `BatchItemResult{ok=false, error}`，不中断其余任务；失败永不影响其余条目。
- 批量渲染会在每张预览旁写入 `.sbp-owner`，包含材质标识、来源目录、贴图路径和预览指纹。
  续跑仅跳过签名检查通过且记录匹配的图片。重名序号换了归属时会重渲，缺少记录的旧预览也会重渲一次。
- `--json` 输出 `succeeded / failed / skipped / total_ms / throughput_per_s / peak_rss_bytes /
  peak_vram_bytes / warnings / detect_warnings` 与逐项明细。

### 1000 套实测（Apple M4）

| 配置 | 结果 |
|------|------|
| 1000 套，64px 贴图 × 4，512²/16spp，4 worker | 10.4 s，**96 图/s**，峰值 RSS 43 MB |
| 200 套，512px 贴图 × 4，512²/16spp，4 worker | 3.4 s，58 图/s，峰值 RSS 102 MB |
| 续跑（第二次运行） | 1000/1000 全部 `skipped`，0 重渲，0.2 s |

`max_in_flight` 的取舍（200 套 512px 贴图，4 worker）：

| `--max-in-flight` | 吞吐 | 峰值 RSS |
|---|---|---|
| 1 | 30.2 图/s | 63 MB |
| 2（默认） | 58.7 图/s | 98 MB |
| 4 | 101.3 图/s | 183 MB |

默认 2 偏保守（面向 2K 贴图 + 1.2 GB 显存预算）；Apple Silicon 统一内存下用
`--max-in-flight 4` 或 `0` 可再快 1.7–1.9 倍。

---

## 6. GUI 编辑器（sbp-gui）

Windows 用户可双击解压目录中的 `sbp-gui.exe`，或在 PowerShell 中执行 `.\sbp-gui.exe --library examples/plank_flooring_04`。以下命令以 macOS 源码构建为例，具体面板和诊断功能因平台而异。

```bash
out/build/macos-release/bin/sbp-gui                        # 打开编辑器
out/build/macos-release/bin/sbp-gui --library libs/ --backend cpu
```

窗口分三块：左侧参数区、右侧预览、底部状态行。预览与导出使用同一条渲染/编码路径，
所见即所得。

首次启动时，界面按系统首选 UI 语言选择中文或英文（中文选中文，其他语言选英文）。可在顶栏的「语言 / Language」菜单选择「简体中文 / English」，切换立即生效；之后会记住选择，并保存到用户预设目录的父级 `ui-language.txt`：Windows 为 `%APPDATA%\ShaderBallPreview\ui-language.txt`，macOS 为 `~/Library/Application Support/ShaderBallPreview/ui-language.txt`。此设置只影响图形界面，不改变 CLI 标志、预设或素材名称。

| 交互 | 行为 |
|------|------|
| 拖动滑杆 / 改颜色 | 每 16 ms 合并提交一次 **640px / 4spp 草稿**（约 60 次/秒），不需要停顿 |
| 停止操作 260 ms | 自动用当前宽高与 `--spp` 提交**全质量**渲染 |
| 切换材质套图 / 环境贴图 | 立即重新 `prepare`（重新解码贴图），随后草稿 + 全质量 |
| 状态行 | 后端、图像尺寸、**实际**采样数、单帧耗时；降级时显示原因 |

面板分区：**材质套图**（目录、扫描、浏览、套图下拉、绑定明细）、**灯光**（主光方位/仰角/强度/尺寸/颜色、
补光、轮廓、平坦环境）、**环境**（贴图下拉、强度、旋转）、**背景与相机**（模式、背景色、
曝光、色调映射、相机方位/俯仰/距离/视野）、**材质响应**（平铺、法线强度、置换强度）、
**预设**、**输出与后端**（宽、高、采样、Metal/CPU、导出 PNG/EXR）。

| 项 | 说明 |
|----|------|
| 默认环境 | 打开即用随仓库/安装包附带的 `assets/envmaps/brown_photostudio_06_1k.hdr`（Poly Haven CC0）；下拉里选「解析式影棚（无贴图）」可回到纯灯光打光 |
| 环境列表 | 便携包从 `<可执行文件目录>/assets/envmaps` 加载 `.hdr` 和 `.exr`，macOS 还列出 `.png` |
| 灯光颜色 | 用十六进制/取色器按 **sRGB** 编辑，内部转线性；背景色本身就是显示空间值 |
| 预设 | 覆盖全部可调参数（除与本机相关的后端），可保存 / 应用 / 删除 / 导入 / 导出；详见下文「预设」 |
| 导出 | 保存面板选择路径；导出任务在后台按全质量渲染后写盘，不阻塞界面 |
| 外观 | **视图 → 外观** 选「跟随系统 / 浅色 / 深色」；运行时跟随 macOS 亮暗切换，无需重启 |
| 体积 | `sbp-gui` 约 2.0 MB，独立可执行体；`macos-lite` 预设不构建它 |

主题是两套完整调色板（浅色偏中性、深色偏冷灰），定义在 `src/gui/theme.hpp`：颜色、圆角、间距、
主按钮（`保存`）都在一处，界面里不再有硬编码颜色。想固定启动主题（截图、演示）用
`SBP_UI_THEME=light|dark sbp-gui`；不设则跟随系统。

### 预设（把满意的效果存下来复用、发给别人）

预设是一个 JSON 文件，包住「一份完整参数快照 + 名称/描述/作者/时间」。三个目录按顺序查找，
后者的同名预设优先：

| 作用域 | 位置 | 用途 |
|--------|------|------|
| 内置 `bundled` | `<可执行文件目录>/Presets/`，开发时仓库根目录 `presets/` | 随包分发的公共预设 |
| 用户 `user` | `~/Library/Application Support/ShaderBallPreview/presets/`（Windows `%APPDATA%\ShaderBallPreview\presets`，Linux `~/.config/ShaderBallPreview/presets`） | 自己调的，保存默认写这里 |
| 材质目录 `material` | 贴图目录（或其一层的 `presets/`）里的 `preset.json` / `*.preset.json` | 跟着素材走的“标准外观” |

窗口里的操作：

| 按钮 | 行为 |
|------|------|
| 下拉框 | 列出三处预设，标签带作用域（内置 / 用户 / 材质目录）；选择只改输入框，不改参数 |
| 保存 | 写入用户目录；同名文件需要**再点一次**确认覆盖 |
| 应用 | 载入所选预设的全部参数；参数被改过后会显示「参数已改动，尚未保存到预设」 |
| 删除 | 仅用户作用域的预设可删，同样二次确认 |
| 导入… / 导出… | 导入会把外部 JSON 规范化后复制进用户目录；导出另存一份可直接发给别人的 JSON |
| 目录 | 在访达中打开用户预设目录 |
| 自动应用同目录 preset.json | 扫描材质目录时，若存在 `preset.json` 或 `*.preset.json` 就自动套用（可关闭） |

跨机器共享的两点处理：

- 预设里的环境贴图是**绝对路径**。载入时若打不开，会依次尝试预设同目录、贴图目录、`textures/`
  下的同名文件；仍找不到就清空该字段并提示「已改用解析式影棚」，而不是留一个坏路径。
- 后端（Metal/CPU）、窗口状态不进预设——它们与本机能力有关，不是“外观”。

文件格式（`settings` 与 CLI/GUI 的 `--settings` 完全同一套 schema，缺失字段取默认值）：

```json
{
  "preset_version": 1,
  "preset": {
    "name": "Studio soft",
    "description": "Two broad sources, low contrast",
    "author": "dunhou",
    "created": "2026-12-08T10:24:00Z"
  },
  "settings": {
    "settings_version": 1,
    "width": 768, "height": 768, "spp": 16,
    "tonemap": "aces", "exposure": 0.1, "tiling": 2.0,
    "background": "solid",
    "lighting": { "key_azimuth_deg": -60, "key_intensity": 2.2, "key_size_deg": 7 },
    "camera": { "pitch_deg": 8, "fov_y_deg": 32 }
  }
}
```

早期只含参数的裸文档（没有 `preset` 包装）仍可直接当预设读取，界面里标为「旧格式文件」。

命令行侧：

```bash
sbp presets                                   # 列出三处可见预设与来源
sbp presets examples/plank_flooring_04 --json # 连同该目录内的 preset.json
sbp render examples/plank_flooring_04 --preset "Studio soft" --out soft.png
sbp render examples/plank_flooring_04 --preset "Studio soft" --width 1024  # 只覆盖宽度
sbp batch  examples --preset "Catalogue flat" --workers 4                  # 整批同一外观
```

`--preset` 提供基准值，之后**只有命令行上真正出现的开关**才覆盖它（其余沿用预设）；
`--preset` 接受预设名或直接的 JSON 路径。

![GUI 编辑器](images/gui_editor_studio.png)

**离屏截图（布局回归）**：

```bash
sbp-gui --capture /tmp/ui.png --frames 150 --preset "Studio soft"
```

在离屏 1440×900 纹理上渲染 UI 并保存 PNG，不依赖窗口可见性，也不受屏幕录制权限限制；
`--frames` 控制等待帧数（让首帧与全质量帧都就绪），`--capture-size 1440x1500` 可换画布尺寸
（看完整长面板时用）。CI 暂未接入（依赖 Metal 设备）。

开发用的诊断开关：

```bash
sbp-gui --capture /tmp/ui.png --frames 140 --drag-test 90 --trace
sbp-gui --exit-after 3            # 3 秒后关窗，回归「退出时崩溃」
SBP_BACKTRACE=1 sbp-gui           # 段错误时把栈打到 stderr（无 crash reporter 时用）
```

> 退出路径有个坑值得记一笔：帧提交到 GPU 后，`ImGui_ImplMetal` 的完成回调是在主队列上跑的，
> 它还会去碰后端的 buffer pool。所以 `shutdown_gui()` **不销毁** ImGui/Metal 上下文——一销毁就可能在
> `ImGui_ImplMetal_RenderDrawData` 的回调里段错误（关窗偶发 139）。反正紧接着就 `terminate`，
> 让系统回收即可；`--exit-after` 就是这条路径的回归开关。

`--drag-test N` 每帧把主光方位推进 3°，模拟连续拖动；`--trace` 为每个出图打印
`queue / render / latency`（提交→可用）。Apple M4 实测：连续拖动时 latency
**p50 5.7 ms、p95 6.6 ms**（640²/4spp 草稿），松手后全质量 768²/16spp 约 15–19 ms。

编辑器用于预览和调参，不含节点编辑。界面需要图形设备和桌面会话，Windows 使用 Direct3D 12，macOS 使用 Metal。中文字形从系统字体加载。

---

## 7. 配置文件（PBR JSON）

`render` 接受 `.pbr.json` 作为输入，等价于"用识别结果渲染，不再推断"：

```bash
sbp render path/to/set/textures/set.pbr.json --out preview.png
```

该文件也可手工编辑（例如把某张图改为 `Roughness`，或修正 `normal_convention`），渲染会完全遵从。注意：手工改过贴图角色后，建议同步删除 `fingerprints` 数组，或让程序重新识别（`--refresh`），否则指纹校验会把文件判为过期并覆盖。

---

## 8. 平台与格式支持

| 项 | 支持 |
|----|------|
| 平台 | macOS 13+（arm64/x86_64，Metal）、Windows 10/11 x64（Direct3D 12） |
| 读取 | PNG（8/16-bit）、JPEG、BMP、TGA、PSD、GIF、HDR、**TIFF**、EXR* |
| 输出 | PNG、JPG、BMP、EXR、无损 WebP |
| 暂不支持 | KTX2 |

\* EXR 读取分两级：内置 tinyexr（默认编译，无额外依赖）覆盖 NONE/RLE/ZIP/ZIPS/PIZ/PXR24；
DWAA/DWAB 需要构建时找到 OpenEXR（`SBP_WITH_EXR=ON`，默认开启，找到即用）。两者都支持扫描线与 tiled、
RGB(A) 或仅 Y 通道。EXR 数据按线性读取，不做 sRGB 解码。

TIFF 读取（内置，无 libtiff 依赖）：条带或瓦片、chunky 布局；压缩 NONE / LZW / Deflate / PackBits；
8/16-bit 无符号整型与 32-bit 浮点；Predictor 1/2；灰度（含 WhiteIsZero）/RGB/调色板。
不支持 CMYK、YCbCr、JPEG-in-TIFF、CCITT 传真、分平面布局——这些会返回明确错误而不是错误解码。
LZW 路径已用 macOS `sips`（libtiff）生成的大图交叉验证（覆盖 9→10→11 位码宽切换）。

输出 EXR 是 fp32（ZIP 压缩），由内置 tinyexr 编码。

### 启用 EXR

**macOS** 可通过 Homebrew 安装。也可用[源码构建脚本](../tools/build_openexr.sh)将依赖装到 `out/deps/openexr`。

```bash
brew install openexr
cmake --preset macos-release -DSBP_WITH_EXR=ON -DCMAKE_REQUIRE_FIND_PACKAGE_OpenEXR=ON
cmake --build --preset macos-release
```

**Windows** 使用支持经典模式的 vcpkg 时，在 x64 开发者 PowerShell 中将 `VCPKG_ROOT` 指向 vcpkg 根目录，再执行以下命令。使用独立构建目录可以避免复用未设置工具链的缓存。

```powershell
vcpkg install openexr:x64-windows
cmake --preset windows-msvc-release -B out/build/windows-exr "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DSBP_WITH_EXR=ON -DCMAKE_REQUIRE_FIND_PACKAGE_OpenEXR=ON
cmake --build out/build/windows-exr
ctest --test-dir out/build/windows-exr --output-on-failure
```

配置输出中应出现 `EXR decoding: enabled (OpenEXR …)`。`CMAKE_REQUIRE_FIND_PACKAGE_OpenEXR=ON` 会让找不到依赖的配置直接失败。

未启用时行为：DWAA/DWAB 的 EXR 绑定仍会被识别并写入侧车，渲染阶段给出 `texture-unreadable`
警告并回退（粗糙度取 `arm.G`、法线用置换图做凹凸），生成流程不中断；ZIP/ZIPS/PIZ 类 EXR 仍可正常解码。

---

## 9. 常见问题

**Q：球体看起来像"糊"了一层？**
A：先看控制台是否有 `texture-unreadable`——若 EXR 未被解码，法线会退化为置换凹凸。若素材是 DWAA/DWAB，需启用 OpenEXR 后重试（§8）。若法线图本身起伏很小（如平板木材 ±0.07），属于素材特征，可调 `--normal-strength 2.0` 观察。

**Q：贴图被识别成两套？**
A：先看该文件的 `matched_rule`：`keyword:<词>` 说明关键字表命中，`regex:<规则>` 说明走的是回退规则。
分辨率 token 在名字任意位置都能被识别（`2048_brick_albedo.png`、`brick_2k_basecolor.jpg` 均可），
所以裂套通常来自"残干不同"——例如 `T_Brick_BaseColor` 与 `Brick_BaseColor` 的残干分别是
`T_Brick` 与 `Brick`，会被当成两套（`T_` 是 UE 的贴图前缀，不参与归一化）。

**Q：同一张贴图出现两次绑定？**
A：专用图与打包图并存（如 `rough.exr` + `arm.jpg`）是设计行为，前者为主、后者为备；渲染器取第一个可读的。

**Q：渲染很慢？**
A：macOS 上默认走 Metal，512²/16spp 约 8 ms；CPU 后端在 512²/16spp 约 30–110 ms（视 CPU）。
若 `--json` 显示 `backend=cpu`，检查是否设置了 `SBP_DISABLE_GPU`，或看 `fallback_reason`。
批量慢先看 `--max-in-flight`（默认 2 会限制并发）与贴图分辨率。
