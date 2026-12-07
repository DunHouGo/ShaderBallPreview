# 使用手册

> 适用于 v0.0.1 当前实现：识别、侧车缓存、单图/批量渲染、灯光控制均已可用；GPU 后端尚未接线（自动降级 CPU）。

---

## 1. 构建

```bash
cmake --preset macos-release          # 或 windows-msvc-release
cmake --build --preset macos-release
ctest --test-dir out/build/macos-release --output-on-failure
```

无 Ninja 时：

```bash
cmake -S . -B out/verify -DCMAKE_BUILD_TYPE=Release -DSBP_WERROR=ON
cmake --build out/verify -j
```

产物：`out/build/<preset>/bin/sbp`。

两种产出形态：

```bash
cmake --preset macos-lite && cmake --build --preset macos-lite   # 564 KB，无额外依赖（无 EXR）
cmake --preset macos-release && cmake --build --preset macos-release  # 939 KB + OpenEXR 6.7 MB
```

精简版对 EXR 绑定会给出 `texture-unreadable` 并回退（粗糙度取 `arm.G`、法线用置换凹凸）。

依赖形态：OpenEXR 以动态库链接（`@rpath`），**本机运行无碍**；若要分发二进制，需随包带上
`libOpenEXR*/libImath*` 或让目标机安装 OpenEXR，也可用 `-DSBP_WITH_EXR=OFF` 产出不依赖 EXR 的精简版。
Metal 为系统框架，无额外分发成本。

---

## 2. 命令总览

```
sbp detect <dir>          扫描目录，识别材质套图并写出 <set>.pbr.json
sbp render <dir|json>     渲染单张材质球预览
sbp batch <dir>           扫描 + 批量渲染
sbp backends              列出可用渲染后端
sbp version               版本与构建信息
```

退出码：`0` 成功；`1` 参数错误；`2` 运行期错误（路径不存在、无可用套图、渲染失败）。

---

## 3. detect

| 选项 | 说明 |
|------|------|
| `--profile <id>` | 只用指定方言（gsg / polyhaven / fab / polygon / generic） |
| `--refresh` | 忽略已有侧车，强制重新识别并覆盖 |
| `--no-cache` | 不读也不写侧车（纯内存识别，适合校验规则） |
| `--json` | 输出机器可读结果（sets / stats / warnings） |
| `--quiet` | 只打印套名与统计行 |

识别流程：

1. 递归扫描（`max_depth=3`），按扩展名白名单过滤，再做魔数校验（防止把改名的非图片当贴图）。
2. 剥离尾部分辨率 token（`1k/2k/4k/8k/16k/512…8192`）→ 从尾部 1–3 个 token 组合查别名表（O(1)），未命中才走 profile 正则。
3. 以"去掉地图标记后的残干"聚类成套；同一角色多文件时专用图优先，打包图（ARM/ORM/RMA）按通道展开。
4. 计算置信度：`≥0.85` 直接接受，`0.60–0.85` 接受并写 warning，`<0.60` 拒绝。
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
| `--out <path>` | `renders/<set>.png` | 可为文件或目录；扩展名决定格式（.png / .jpg） |
| `--width` / `--height` | 512 / 512 | 输出尺寸 |
| `--spp` | 16 | 每像素超采样数（1–64），内部按 `ceil(sqrt(spp))²` 网格抖动 |

### 灯光

| 选项 | 默认 | 对应参考查看器 |
|------|------|----------------|
| `--key-azimuth <deg>` | 40 | 主光方位角 |
| `--key-elevation <deg>` | 35 | 主光仰角 |
| `--key-intensity <f>` | 1.5 | 主光强度（0..10） |
| `--key-color <hex>` | FFF5E6 | 主光色（按 sRGB 输入，内部转线性） |
| `--key-size <deg>` | 3 | 主光发光面角半径：加宽高光与阴影半影 |
| `--fill-intensity <f>` | 0.3 | 补光强度 |
| `--fill-color <hex>` | B8CFF2 | 补光色 |
| `--rim-intensity <f>` | 1.0 | 轮廓软箱强度（仅解析式环境） |
| `--ambient <f>` | 0 | 平坦环境项，直接加到漫反射 |
| `--envmap <path>` | 空 | 等距柱状环境贴图（HDR/EXR/PNG），空则用解析式影棚 |
| `--env-intensity <f>` | 1.0 | 环境总倍率 |
| `--env-rotation <deg>` | 0 | 环境绕 Y 旋转（贴图与软箱同时旋转） |
| `--exposure <stops>` | 0 | 曝光，`2^stops` 乘子 |
| `--tonemap <name>` | aces | aces / agx / reinhard / linear |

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
| `--tiling <f>` | 2.0 | UV 在球面上的重复次数 |
| `--normal-strength <f>` | 1.0 | 法线图强度，0 关闭 |
| `--height-strength <f>` | 0.35 | 置换图转凹凸的强度；与法线图**叠加**而非替代（0 关闭） |
| `--bg solid｜transparent｜gradient` | solid | 背景模式 |
| `--bg-color <hex>` | 17191D | 纯色背景，按 **sRGB 十六进制**精确输出 |
| `--floor` / `--no-floor` | 关 | 影棚地面与接触阴影；`transparent` 下必须显式 `--floor` 才开启 |

### 相机

| 选项 | 默认 |
|------|------|
| `--camera-yaw <deg>` | 0 |
| `--camera-pitch <deg>` | 9 |
| `--distance <f>` | 1.0（1.0 = 球体约占画面 72%） |

### 背景语义（重点）

背景属于**显示空间**，不经过曝光与色调映射：

| 模式 | 输出 |
|------|------|
| `solid` | 每个背景像素等于 `--bg-color` 的十六进制值（如 `F2F2F2` → 242,242,242），`--exposure` 不影响背景 |
| `transparent` | 背景像素 `RGBA = (0,0,0,0)`，球体边缘按覆盖率合成 alpha，可直接合成到任意底图 |
| `gradient` | 竖直渐变（显示空间取值），配合 `--floor` 得到影棚观感 |

地面在 `solid`/`gradient` 下可选（默认关闭），其远端淡出目标就是背景色，因此不会出现地平线接缝；
在 `transparent` 下默认关闭——否则地面会变成覆盖下半屏的不透明薄片。

### 后端

| 选项 | 说明 |
|------|------|
| `--backend metal｜cpu` | 缺省按 `vulkan → metal → cpu` 探测；显式指定不可用后端会直接报错 |
| `--json` | 输出含 `stats.backend / device / cpu_ms / gpu_ms / fell_back / warnings` |

macOS 默认走 **Metal 计算后端**：无窗口、无交换链，统一内存直接回读；MSL 在启动时编译并缓存 pipeline。
CPU 后端保留为参考实现与降级路径，两者共用同一套槽位解析与着色语义。

实测（Apple M4，同一素材，512² @16spp）：

| 场景 | Metal | CPU |
|------|-------|-----|
| 纯色背景（默认，无地面） | **5.8 ms** | 56 ms |
| 透明背景 | 3.7 ms | — |
| 影棚（渐变 + 地面） | 17.8 ms | — |
| 1024² @32spp（含地面） | 105 ms | 919 ms |
| 进程冷启动（含着色器编译） | 0.18 s | — |
| 批量 3 套 @512²，4 worker | 246 ms（12.2 图/s） | — |

性能优化记录（M2 → M2.4，同一机器同一素材）：

| 措施 | 效果 |
|------|------|
| 纹理改用 `RGBA16Float`（半精度） | 纹理带宽减半，24–33 → 17–27 ms |
| 打包图复用一次采样（roughness/metallic 同源） | 每采样少一次双线性取样 |
| 背景快速路径（中心光线判定无交点即跳过整个采样循环） | 纯色背景 17 → 5.8 ms |
| 地面默认关闭（`--floor` 显式开启） | 目录缩略图场景不再为地面付 3 倍成本 |
| 进程内共享 `MTLLibrary` / pipeline | 批量多 worker 只编译一次着色器 |

批量场景下每个 worker 各持一个后端实例；单套 ~175–200 ms（含地面）中，贴图解码（EXR/JPEG）与上传占主要部分。

CPU 与 Metal 的画面一致性：512² 全图 PSNR 67 dB，测试内 96² PSNR 58.7 dB；同输入多次渲染字节一致。

---

## 5. batch

```bash
sbp batch <library> --out renders/ --width 512 --spp 16 --workers 4
```

行为：

- 先 `detect` 一次，再按 `filename_pattern`（默认 `{set_name}_{w}x{h}.png`）输出。
- 每 worker 独立后端实例；`max_in_flight` 限制同时驻留材质数（显存保护）。
- 单套失败只记录 `BatchItemResult{ok=false, error}`，不中断其余任务。
- 目标文件已存在则跳过（`skipped`），支持断点续跑。
- `--json` 输出 `succeeded / failed / skipped / total_ms / throughput_per_s` 与逐项明细。

---

## 6. 配置文件（PBR JSON）

`render` 接受 `.pbr.json` 作为输入，等价于"用识别结果渲染，不再推断"：

```bash
sbp render path/to/set/textures/set.pbr.json --out preview.png
```

该文件也可手工编辑（例如把某张图改为 `Roughness`，或修正 `normal_convention`），渲染会完全遵从。注意：手工改过贴图角色后，建议同步删除 `fingerprints` 数组，或让程序重新识别（`--refresh`），否则指纹校验会把文件判为过期并覆盖。

---

## 7. 平台与格式支持

| 项 | 支持 |
|----|------|
| 平台 | macOS 13+（arm64/x86_64）、Windows 10/11 x64 |
| 读取 | PNG（8/16-bit）、JPEG、BMP、TGA、PSD、GIF、HDR、EXR* |
| 输出 | PNG、JPG |
| 暂不支持 | TIFF、KTX2 |

\* EXR 需在构建时启用 OpenEXR（`SBP_WITH_EXR=ON`，默认开启，找到即用）。支持任意压缩（NONE/RLE/ZIP/ZIPS/PIZ/**DWAA/DWAB**）、扫描线或 tiled、RGB(A) 或仅 Y 通道。EXR 数据按线性读取，不做 sRGB 解码。

### 启用 EXR

```bash
# 系统包（推荐）
brew install openexr                       # macOS
vcpkg install openexr:x64-windows          # Windows
sudo apt install libopenexr-dev libimath-dev   # Debian/Ubuntu

# 或从源码装到 out/deps/openexr（无包管理器时）
./tools/build_openexr.sh

# 然后重新配置即可看到：-- EXR decoding: enabled (OpenEXR 3.2.4)
cmake --preset macos-release
```

未启用时行为：EXR 绑定仍会被识别并写入侧车，渲染阶段给出 `texture-unreadable` 警告并回退（粗糙度取 `arm.G`、法线用置换图做凹凸），生成流程不中断。

---

## 8. 常见问题

**Q：球体看起来像"糊"了一层？**
A：先看控制台是否有 `texture-unreadable`——若 EXR 未被解码，法线会退化为置换凹凸。启用 OpenEXR 后重试（§7）。若法线图本身起伏很小（如平板木材 ±0.07），属于素材特征，可调 `--normal-strength 2.0` 观察。

**Q：贴图被识别成两套？**
A：分辨率 token 未落在末尾（如 `2048_brick_albedo.png`）。命名规范要求分辨率在尾部，或直接 `--profile` 限定方言后重试。

**Q：同一张贴图出现两次绑定？**
A：专用图与打包图并存（如 `rough.exr` + `arm.jpg`）是设计行为，前者为主、后者为备；渲染器取第一个可读的。

**Q：渲染很慢？**
A：CPU 后端在 512²/16spp 约 100–170 ms（M2 Pro）；1024² 约 4 倍。GPU 后端接线后预期降到 30–80 ms。
