# ShaderBallPreview 开发计划

> 版本：v0.1（M0 立项基线）  
> 目标平台：Windows 10/11 x64、macOS 13+（arm64 / x86_64）  
> 语言标准：C++23  
> 文档定位：本文件是范围、模块契约、里程碑与验收标准的唯一事实来源；`docs/PBR_RECOGNITION.md` 与 `docs/BENCHMARK_PLAN.md` 是第 6、12 章的展开。

---

## 1. 目标与非目标

### 1.1 目标

| # | 目标 | 可验证形式 |
|---|------|-----------|
| G1 | 一条命令把 PBR 贴图目录渲染成材质球预览图 | `sbp render <dir> --out a.png` 退出码 0 且产出可解码 PNG |
| G2 | 自动识别主流套图命名（PascalCase / `<asset>_<map>_<res>` / UE 单字母代码 / 分隔符混用 / 中文），厂商无关 | 标注语料上贴图级角色准确率 ≥ 95% |
| G3 | 识别结果以 `<set>.pbr.json` 落盘，二次运行零重复识别 | 侧车命中时检测耗时 ≤ 0.3 ms/套，且不重新求值规则 |
| G4 | GPU 优先渲染，无可用设备时可靠降级 | 后端选择记录 `backend` 与 `fell_back`，CI 无 GPU 仍能出图 |
| G5 | 批量生成，失败不中断 | 1000 套输入产出 1000 条结果条目，`continue_on_error` 生效 |
| G6 | 提供 Python 绑定与 MCP 接口 | `import sbp` 可用；MCP 客户端可列出并调用 7 个工具 |
| G7 | 轻量：按**最终产物**衡量——单文件、无额外运行时、拷贝即用 | 精简版单文件 ≤ 800 KB 且 0 个额外 dylib；完整版二进制 ≤ 2 MB（EXR 依赖单列）；冷启动到首图 ≤ 2 s |

### 1.2 非目标（本期明确不做）

- 不做材质创作编辑器、不做节点图；材质语义由识别结果决定。
- 不做离线路径追踪的最终质量渲染；目标是最多 64 spp 的实时级预览。
- 不引入 OpenUSD / Qt / Python 运行时作为 C++ 核心依赖（绑定与 MCP 为可选目标）。
- 不做色彩管理的完整 ICC 流程；仅按角色做 sRGB / Linear 解码。
- 不做网络服务、不做多机分布式渲染。

### 1.3 轻量的定义（2026-12-08 修订）

早期把轻量理解为「代码与依赖轻」（单头文件、无框架）。产品侧定义更严格：
**轻量 = 交付的最终产物轻**——一个可执行文件、无额外运行时、无安装器，体积与依赖数量是一等指标。
该定义直接决定了技术栈取舍（平台原生 GPU 后端优于跨平台运行时），详见 ADR 0003。

### 1.3.1 设计原则

1. **识别是数据，不是代码。** 主路径是一张厂商无关的关键字表（`src/pbr/name_match.cpp`）；
   关键字表也覆盖不了的奇特布局，再加 `profiles/*.json` 回退规则，同样不改 C++。
2. **缓存必须自证新鲜。** 侧车文件内嵌贴图指纹（size + mtime + hash64），过期即重识别。
3. **三条入口共享一份语义。** CLI、Python、MCP 全部走 `include/sbp/api.hpp`，禁止平行实现。
4. **GPU 是快路径，不是唯一路径。** CPU 后端必须能出图，否则 CI 与服务器场景失效。
5. **失败必须可归因。** 所有错误携带 `ErrorCode` 与 `context`（路径 / 正则 / 工具名）。

---

## 2. 关键决策

### 2.1 渲染后端选型

| 方案 | 优点 | 缺点 | 结论 |
|------|------|------|------|
| **Vulkan 1.3 + MoltenVK** | 一套 API 覆盖 Win/macOS；单一 SPIR-V 着色器源；离屏渲染无需窗口/交换链，天然适合批量 | macOS 需随包分发 MoltenVK；需自建内存/同步样板 | **采用（主路径）** |
| Metal + D3D12 原生双后端 | 各自平台最贴合，macOS 无第三方运行时 | 两套着色器语言（MSL+HLSL）、两套资源模型，维护成本约 1.8× | 备选，`IRenderBackend` 已预留 |
| WebGPU / Dawn | 未来可接自研 WebGPU 渲染器 | Dawn 依赖体积大（>30 MB），与"轻量"冲突 | 暂不采用 |
| OpenGL 4.1 FBO | 实现量最小 | macOS 已废弃且驱动行为不一致 | 仅作 CPU 之外的兜底讨论 |
| 纯 CPU 光线追踪 | 零驱动依赖、结果确定 | 512²×64spp 预计数百 ms~秒级，不满足批量预算 | 仅作 CI 兜底 |

选择依据：批量场景的核心约束是"每套材质一份离屏图像"，不需要窗口系统；Vulkan 的离屏渲染路径在 Windows 与 macOS（经 MoltenVK）上行为一致，且 `IRenderBackend` 抽象使得后续替换为原生 Metal/D3D12 或自研 WebGPU 后端时不触碰上层。详见 `docs/adr/0001-render-backend.md`。

> **2026-12-08 修订（ADR 0003）**：按"轻量 = 最终产物轻"的判据，macOS 改为**平台原生 Metal**
> （系统框架，0 分发字节），Vulkan/MoltenVK 降为可选后端（loader/MoltenVK 需随包分发）。
> 当前实现：macOS Metal + CPU；Windows Direct3D 12 + CPU（同一份 `SbpPbrParams` 参数块，MSL 与 HLSL 各自实现同一套着色数学）。

### 2.2 依赖清单（刻意保持最小）

| 依赖 | 用途 | 形态 | 阶段 |
|------|------|------|------|
| Vulkan SDK / MoltenVK | GPU 后端（可选，macOS 已改用 Metal） | 系统或随包 | M2（可选） |
| glslang / shaderc | 编译期把 GLSL 编成 SPIR-V | 构建期，产物内嵌 | M2 |
| stb_image / stb_image_write | PNG/JPG 编解码 | 单头文件 | M1 |
| tinyexr + miniz | EXR 读写（NONE/RLE/ZIP/ZIPS/PIZ/PXR24）与 Deflate | 单头文件 | M2（已完成） |
| nlohmann/json | 侧车与 profile 解析 | 单头文件 | M1 |
| pybind11 | Python 绑定 | 构建期 | M4 |
| Google Benchmark | 微基准 | 仅 bench 目标 | M5 |
| Catch2 | 单元测试 | 仅 tests 目标 | M1 |

约束：核心库 `sbp_core` 的**传递依赖为零**（仅标准库 + 单头文件库），保证 Python wheel 与 MCP 服务器体积可控。

---

## 3. 初始仓库目录结构

```
ShaderBallPreview/
├── CMakeLists.txt              # 顶层构建：C++23、警告策略、可选目标开关
├── CMakePresets.json           # macos-{debug,release} / windows-msvc-{debug,release} / bench
├── .github/workflows/ci.yml    # 两平台 × 两配置构建 + CTest + CLI 冒烟
├── include/sbp/                # 唯一公共头文件树（对外 ABI）
│   ├── api.hpp                 # 公共门面：detect_folder / render_preview / run_batch
│   ├── core/{result,log}.hpp   # Result<T>、日志门面、ScopedTimer
│   ├── pbr/{material,profile,detector,serializer}.hpp
│   ├── render/backend.hpp      # IRenderBackend / RenderSettings / ImageBuffer
│   └── batch/batch.hpp         # BatchSpec / BatchEngine / BatchReport
├── src/
│   ├── cli/main.cpp            # sbp 可执行体（参数面已冻结）
│   ├── core/                   # 结果类型实现、线程池、文件系统工具
│   ├── pbr/                    # 检测器、规则编译、侧车读写
│   ├── render/                 # vulkan/ metal/ cpu/ 三个后端 + 后端注册表
│   ├── batch/                  # 任务扇出、进度、断点续跑
│   ├── gui/                    # Dear ImGui + Metal 图形编辑器（独立目标）
│   └── mcp/                    # stdio JSON-RPC MCP 服务器
├── shaders/glsl/               # pbr.vert/frag、prefilter.comp、tonemap.frag
├── bindings/python/            # pybind11 模块 + pyproject.toml + pytest
├── profiles/                   # 回退规则（JSON，仅在关键字表未覆盖时才需要）
├── assets/envmaps/             # 内置中性影棚 HDRI（约 1 MB，KTX2 压缩）
├── tests/{unit,integration,data}   # 单测、端到端、标注语料
├── bench/{micro,e2e,baseline}  # 微基准、端到端脚本、性能基线 JSON
├── docs/                       # 本计划、识别规范、基准方案、ADR
└── tools/                      # 语料标注、正则回归、golden image 更新脚本
```

目录约定：

- `include/sbp` 下任何头文件被外部直接 include 后必须能编译（无隐藏私有依赖）。
- `src/<module>` 与 `include/sbp/<module>` 一一对应，禁止跨模块直接访问私有实现。
- 数据文件（profiles、envmaps）随二进制安装，路径通过 `SBP_DATA_DIR` 运行时注入，不写死绝对路径。

---

## 4. 模块划分与依赖规则

### 4.1 模块职责

| 模块 | 职责 | 关键类型 | 不做什么 |
|------|------|---------|---------|
| `core` | 错误模型、日志、计时、线程池、文件扫描 | `Result<T>`、`Error`、`ScopedTimer` | 不感知 PBR 语义 |
| `pbr.model` | 规范角色枚举、材质模型、色彩空间 | `TextureRole`、`MaterialSet`、`MapBinding` | 不读文件 |
| `pbr.profile` | 回退规则描述：规则表与打包通道 | `NamingProfile`、`RoleRule` | 不扫描目录 |
| `pbr.detect` | 文件名切分、规则求值、集合聚类、置信度 | `Detector`、`DetectReport` | 不做图像解码 |
| `pbr.serialize` | `.pbr.json` 读写、指纹、版本兼容 | `write_sidecar`、`read_sidecar` | 不推断角色 |
| `render.backend` | 后端抽象、设备选择、降级 | `IRenderBackend`、`BackendSelection` | 不含业务规则 |
| `render.vulkan` | 实例/设备/离屏目标/管线/IBL | — | 不读侧车 |
| `render.cpu` | 简易光线-球求交 + IBL 近似 | — | 不作为默认路径 |
| `batch` | 扇出、并发上限、进度、续跑、统计 | `BatchEngine`、`BatchReport` | 不实现渲染细节 |
| `gui` | 交互调参、预览显示、预设与导出（独立可执行体） | — | 不含业务规则，一律走 `api.hpp`/`render.backend` |
| `mcp` | stdio JSON-RPC、工具 schema、参数校验 | — | 不重复实现业务 |
| `bindings.python` | 类型映射、GIL 释放、异常转换 | — | 不重复实现业务 |

### 4.2 依赖方向（只允许向下）

```
        cli        bindings.python        mcp
          \              |               /
           \             v              /
            +--------> api.hpp <-------+
                          |
                  +-------+--------+
                  |                |
                batch           render.backend
                  |                |
                  v                v
              pbr.detect      render.vulkan / render.metal / render.cpu
                  |                |
                  v                |
              pbr.serialize    core (result, log, fs, thread)
                  |
              pbr.profile
                  |
              pbr.model
```

规则：

1. `pbr.*` 不得依赖 `render.*`；渲染器消费 `MaterialSet`，反向禁止。
2. `render.*` 不得依赖 `batch`；批量由 `batch` 编排。
3. `api.hpp` 是唯一汇聚点；任何前端不得直接 include `pbr.detector.hpp` 之外的私有头。
4. 循环依赖出现即视为设计缺陷，CI 中以 `cmake --graphviz` + 脚本检查（M5 加入）。

---

## 5. 数据模型与 PBR JSON 契约

### 5.1 规范角色

`BaseColor, Metallic, Roughness, Normal, Height, AmbientOcclusion, Emissive, Opacity, Specular, Glossiness, Sheen, Clearcoat, ClearcoatRoughness, Anisotropy, Transmission, Ior, Subsurface`

材质模型：`MetallicRoughness`（默认）、`SpecularGlossiness`、`OpenPbr`。判定规则：出现 `Specular`+`Glossiness` 且无 `Metallic` → 判为 `SpecularGlossiness`；出现 `Clearcoat`/`Sheen`/`Transmission` 等扩展角色 → 标记 `OpenPbr` 能力集（预览仍按 MR 近似，侧车中记录能力）。

### 5.2 侧车文件

命名：`<set-name>.pbr.json`，与贴图同目录；写盘为"临时文件 + 原子 rename"，避免批量中断留下半文件。

```json
{
  "schema_version": 1,
  "generator": { "name": "ShaderBallPreview", "version": "0.1.0" },
  "detected_at": "2026-12-08T02:00:00Z",
  "set": {
    "id": "b3f1c2a4e5d60789",
    "name": "rock_boulder_02",
    "source_dir": "/libs/polyhaven/rock_boulder_02",
    "profile": "generic",
    "model": "MetallicRoughness",
    "confidence": 0.94,
    "required_coverage": 1.0
  },
  "maps": [
    { "role": "BaseColor", "path": "textures/rock_boulder_02_diff_4k.jpg",
      "colorspace": "Srgb", "confidence": 1.00, "rule": "keyword:diff",
      "channel": "RGB", "evidence": "token:diff" },
    { "role": "Roughness", "path": "textures/rock_boulder_02_arm_4k.jpg",
      "colorspace": "Linear", "confidence": 0.95, "rule": "keyword:arm",
      "channel": "G", "evidence": "packed:arm" },
    { "role": "Normal", "path": "textures/rock_boulder_02_nor_gl_4k.jpg",
      "colorspace": "Raw", "confidence": 1.00, "rule": "keyword:norgl (opengl)",
      "normal_convention": "opengl" }
  ],
  "warnings": [],
  "fingerprints": [
    { "path": "textures/rock_boulder_02_diff_4k.jpg",
      "size": 10485760, "mtime_ns": 1712345678901000000, "hash64": "0x9a3c...7f" }
  ]
}
```

约定：

- `path` 一律相对于 `set.source_dir`，保证素材库整体迁移后侧车仍有效。
- `schema_version` 单调递增；读到更高版本 → 返回 `Unsupported`，**不覆盖**原文件，交由用户升级工具。
- `fingerprints` 缺省允许（手工编写的侧车），此时 `cache=Prefer` 视为可信但记录 `warning: no-fingerprint`。
- `normal_convention` 取值 `opengl` / `directx`，`directx` 在渲染前翻转绿通道。

---

## 6. 识别引擎（摘要，详见 `docs/PBR_RECOGNITION.md`）

三层匹配，热路径不使用回溯型正则：

1. **L1 词法层（O(1)）**：切分文件名主干为 token，忽略分辨率 token（`1k/2k/4k/8k`、`1024/2048`），把末尾 1–3 个 token 规范化（小写、去分隔符）后查别名哈希表 → 角色。
2. **L2 结构层（编译期预编译正则）**：仅对含 `_gl/_dx`、`_2K`、`orm/arm/rma` 等结构信息的文件名启用；正则锚定为 `$` 结尾，禁用嵌套量词，单条限时 1 ms 超时保护。
3. **L3 集合层**：按"去掉角色 token 后的残干"聚类成套；用跨文件投票修正 L1/L2 的低置信结果（例如同组内 3 个文件都有 `_4k` 且命名一致，则提升整体置信度）。

默认置信阈值：`≥0.85` 静默接受；`0.60–0.85` 接受并记 `warnings`；`<0.60` 拒绝并进入报告待办列表（不写侧车）。

主要防线：token 边界锚定（避免 `normal` 命中 `abnormal_wall`）、魔数校验（避免把 `.psd` 改名成 `.png` 后误判）、冲突角色降级（同角色两文件时保留高分并将另一个写入 `warnings`）。

---

## 7. 渲染管线

```
MaterialSet ──┬─> 纹理解码(角色→色彩空间, mip, 打包通道拆分)
              ├─> 解析式材质参数(标量回退: metallic/roughness/ior)
              ├─> IBL: 预过滤 GGX 环境图 (KTX2, 6 级 mip) + 解析主光
              └─> 材质球几何(程序化车削 + 倒角)
                          │
                          v
              离屏渲染 (VkImage, 无交换链) ── 64 spp 累加 ──> ACES/AgX ──> sRGB
                          │
                          v
                  readback → PNG/JPG/EXR
```

关键约束：

- **无窗口**：后端只创建离屏目标，禁止 `VK_KHR_surface`，保证服务器与 CI 可用。
- **确定性**：固定采样序列（Sobol/Hammersley + 固定 scramble seed），同输入同输出像素哈希一致。
- **预算**：512×512 / 64 spp / 6 张 2K 贴图，GPU 显存 ≤ 1.2 GB；纹理按需降采样到 2K 上限（可配 4K）。
- **降级**：`create_backend` 失败 → CPU 后端（256²/32spp 上限）并在 `RenderStats.fell_back` 与 `fallback_reason` 中说明。
- **色彩**：`BaseColor/Emissive/Opacity` 走 sRGB→线性；`Normal/Height/AO/Metallic/Roughness` 直接线性读取，`Raw` 表示不做任何解码。

材质球几何：M2 采用程序化车削体（球体 + 45° 倒角 + 背面平板），UV 球作为兜底；M6 再提供可选 `C4D 风格` 双球组合。

---

## 8. 批量与并发

- 线程模型：N worker（默认 `min(hardware_concurrency, 4)`），每 worker 独立 `IRenderBackend` 实例，避免跨线程共享命令缓冲。
- 显存保护：`max_in_flight` 限制同时驻留的材质数（默认 2），超出则排队。
- 续跑：`skip_existing=true` 时若目标文件存在且 `pbr.json` 指纹未变则跳过并计 `skipped`。
- 错误隔离：单套失败记录 `BatchItemResult{ok=false, error}`，不中断其余任务。
- 可观测：`ProgressCallback(done, total, item)`；CLI 打印单行进度（`--quiet` 关闭），`--json` 输出最终报告。

---

## 9. Python 绑定与 MCP 接口

### 9.1 Python（`import sbp`）

```python
import sbp

sets = sbp.detect("libs/", refresh=False)   # 关键字表默认全开，无需指定厂商方言
print(len(sets), sets[0].name, sets[0].confidence)

sbp.render(sets[0], out="preview.png", width=512, height=512, spp=64)

report = sbp.render_many("libs/", out_dir="renders/", workers=4)
print(report.succeeded, report.failed, report.throughput_per_s)

cfg = sbp.read_config("libs/rock_boulder_02.pbr.json")   # MaterialSet
sbp.write_config(cfg, "libs/rock_boulder_02.pbr.json")
```

约定：返回类型是 pybind11 绑定的 C++ 值类型（`MaterialSet`、`BatchReport`），属性只读；长任务释放 GIL（`py::gil_scoped_release`），异常统一映射为 `RuntimeError` 子类并保留 `ErrorCode`。

#### 9.1.1 版本覆盖与 wheel 形态（2026-12-08 实测结论）

`pyproject.toml` 已声明 `requires-python = ">=3.9"`。PyPI 上"pip 能装、3.9+ 可用"有两种实现，实测差异如下：

| 方案 | wheel tag | 覆盖 | pip 行为 | 实测结论 |
|------|-----------|------|----------|----------|
| pybind11 常规（每版本一份） | `cp39-cp39` … `cp314-cp314` | 3.9 / 3.10 / 3.11 / 3.12 / 3.13 / 3.14 | 按本机解释器挑对应 wheel；缺失时回落到 sdist 现场编译 | **可行**，cibuildwheel 一条矩阵即可 |
| pybind11 + `Py_LIMITED_API`（abi3） | `cp39-abi3` | 3.9+ 单 wheel | 不挑 Python 版本 | **不可行**：pybind11 2.13.6 与 3.1.0 在 `Py_LIMITED_API` 下各报 20 处错误（`Py_buffer` 未声明、`PyTypeObject` 不完整、`PyList_GET_ITEM` 缺失）。两个版本的源码里只有 1 处提及 `Py_LIMITED_API`，即**从未支持** limited API |
| nanobind `STABLE_ABI`（linked） | `cp312-abi3` | 3.12+ 单 wheel | 不挑 Python 版本 | 可行但下限高：CMake 要求 `Development.SABIModule` 且 `Python_VERSION >= 3.12`；实测 3.13 编出 `sbp_probe.abi3.so`，在 3.13 / 3.14 加载成功，在 3.10 报 `symbol not found: _PyErr_GetRaisedException`。3.10/3.11 需 split 模式（`BACKEND_MODULE`） |
| 纯 Python + 子进程调 CLI | `py3-none-any` | 全部 | 无 ABI 依赖 | 可行但每张图多 90–130 ms 进程启动；仅在批量（一次调用多处渲染）时才划算 |

决策：走**常规 per-version wheel + sdist 兜底**。理由：
1. pybind11 不支持 limited API 是硬事实，abi3 路线必须换绑定层（nanobind 或手写 C 扩展），与本项目"公共契约只在 `api.hpp`、GUI/MCP/Python 共用一条实现"的取舍不冲突，但会引入第二次绑定重写；
2. 6 份 wheel 是行业标准做法，用户侧 `pip install sbp` 无感知；
3. sdist 兜底保证 3.15 发布当天也能装（需本地 Xcode/CLT）。

平台 tag 由 `CMAKE_OSX_DEPLOYMENT_TARGET=13.0` 决定 → `macosx_13_0_arm64` / `macosx_13_0_x86_64`；Windows 侧为 `win_amd64`。这是 pip 唯一会"挑"的维度，无法规避。

另一条硬约束：wheel 必须带上 OpenEXR 才支持 DWA EXR；若要"零依赖 wheel"，构建时用 `-DSBP_WITH_EXR=OFF`（683 KB、0 个非系统 dylib），DWA 素材退化为 `texture-unreadable` + 凹凸回退。

### 9.2 MCP（stdio JSON-RPC 2.0）

| 工具 | 入参 | 出参 |
|------|------|------|
| `sbp_version` | — | `{version, git_sha, build_type, backends[]}` |
| `sbp_list_backends` | — | `{backends:[{name, is_gpu, device}]}` |
| `sbp_detect_materials` | `{path, profiles? (仅回退规则), refresh?, max_depth?}` | `{sets:[...], stats:{files, sets, sidecar_hits, elapsed_ms}}` |
| `sbp_read_pbr_config` | `{path}` | `{material_set}` |
| `sbp_write_pbr_config` | `{path, material_set}` | `{ok, path}` |
| `sbp_render_preview` | `{path \| set_id, out, width?, height?, spp?, backend?}` | `{out, stats:{backend, gpu_ms, samples}}` |
| `sbp_batch_render` | `{path, out_dir, width?, spp?, workers?, skip_existing?}` | `{succeeded, failed, skipped, total_ms, throughput_per_s}` |

约束：只读工具无副作用；写操作（`write_pbr_config` / `batch_render`）在 `dry_run=true` 时仅返回计划；所有路径参数必须是绝对路径且在 `--allow-roots` 白名单内（默认当前工作目录），防止越权写入。

---

## 10. 开发阶段安排

总计 7.5 周（1 人全职节奏；并行开发按 5 周压缩，需明确并行边界）。

### 10.0 当前实施状态（2026-12-07）

| 里程碑 | 状态 | 证据 |
|--------|------|------|
| M0 | 完成 | 两平台构建配置、CI、API 契约、CTest 通过 |
| M1 | 完成 | `sbp detect` 在 `examples/plank_flooring_04`（Poly Haven 1K）上识别 8 条绑定，conf=1.00；侧车命中 0.68 ms/套（冷 20 ms/套）。**注**：当时报告的 `profile=polyhaven` 是厂商猜测，已按 M1.5 的厂商无关匹配移除，现为 `generic` |
| M2 | 完成（macOS） | Metal GPU 后端：512²/16spp **7.8 ms**、512²/64spp **17.9 ms**（预算 120 ms）、1024²/32spp 19.1 ms；CPU 参考实现 512²/16spp 29–110 ms；一致性 PSNR 41–67 dB；GPU 初始化失败自动降级 CPU（`fell_back` + `fallback_reason`），`SBP_DISABLE_GPU=1` 可强制走 CPU。Windows GPU（D3D12）：512²/16spp **5.0 ms**、256²/36spp 3.6 ms、1024²/64spp 16.8 ms，与 CPU 的 PSNR ≥ 41 dB（无贴图场景逐字节一致） |
| M2.1 | 完成 | EXR 两级解码：内置 tinyexr（无依赖，NONE/RLE/ZIP/ZIPS/PIZ/PXR24）+ 可选 OpenEXR（DWAA/DWAB）；tiled、Y 通道、EXR 输出（fp32/ZIP） |
| M2.2 | 完成（macOS） | 读取 PNG/JPG/BMP/TGA/PSD/GIF/HDR/TIFF/EXR；TIFF 内置解码（条带/瓦片、NONE/LZW/Deflate/PackBits、8/16-bit、float32、Predictor 2、灰度/RGB/调色板），LZW 用 libtiff 生成的大图交叉验证；KTX2 仍未覆盖 |
| M2.3 | 完成（macOS） | Metal 着色器运行时编译（无需离线工具链），已适配 MSL 4 的地址空间规则；Vulkan 按 ADR 0003 降为可选 |
| M2.4 | 完成 | 背景模式：透明 alpha / 纯色（按 sRGB 精确输出），显示空间合成；背景快速路径与半精度纹理优化 |
| M2.5 | 完成 | 等距柱状环境贴图（HDR/EXR/PNG，CPU 预滤波 mip + 32×16 辐照度，双后端共用）；细粒度灯光：主光色/尺寸、补光色、轮廓强度、平坦环境；环境模式 CPU/GPU 一致性 41–63 dB |
| M2.6 | 完成 | tinyexr + miniz 内置：精简版 683 KB 且 0 个非系统 dylib，常见 ZIP/PIZ EXR 无需 OpenEXR |
| M2.7 | 完成（macOS） | GUI 编辑器 `sbp-gui`：Dear ImGui + Metal，拖动草稿（640/4spp）/ 松手全质量；套图切换、全部灯光与背景参数、Metal/CPU 切换、PNG/EXR 导出、预设 JSON（复用 `settings_io`）；离屏 `--capture` 可做布局回归 |
| M3 | 完成（macOS） | 1000 套 @512²/16spp 4 worker：10.4 s（**96 图/s**），1000 条结果齐全，峰值 RSS 43 MB；续跑 1000/1000 跳过；错误隔离与 `--stop-on-error` 的条目完整性有测试；`max_in_flight` 信号量、图片原子写、峰值 RSS 上报 |
| M1.1 | 完成（2026-12-08） | 识别加固：分辨率 token 大小写（`_4K` vs `_4k`）不再把一套图拆碎；L2 正则命中同样剥残干；`--max-depth`（0..64）与 `depth-truncated` 警告；`unrecognized-group` 取代静默丢弃；`auto_accept_confidence` / `max_files_per_set` 接线；批量同名输出自动消歧（`name-collision`）。新增 `sbp_detect_tests`（24 项断言），ctest 6 项全绿 |
| M4–M6 | 未开始 | 预设暂不启用 PYTHON/MCP 目标（骨架未落地前会让 `cmake --preset` 失败）；Python 版本策略见 §9.1.1 |

偏差说明：M2 以 CPU 后端先行，是为了在没有 Vulkan SDK 的环境下先打通"识别→出图→参数调优"的闭环并用真实素材验证着色正确性；GPU 后端仍需按 ADR 0001 接线，验收预算不变。

| 阶段 | 周期 | 交付物 | 退出条件（可机械判定） |
|------|------|--------|----------------------|
| **M0 骨架** | 0.5 周 | 仓库结构、CMake/Presets/CI、`api.hpp` 契约、CLI 参数面、profile 草案 | 两平台 CI 绿；`sbp version` / `sbp --help` 正常；CTest 1 项通过 |
| **M1 识别内核** | 1.5 周 | `pbr.model/profile/detect/serialize` 实现、`sbp detect`、200 套标注语料、单测 | 语料准确率 ≥ 95%；侧车往返字节级稳定；单套检测 p95 ≤ 3 ms |
| **M2 渲染后端** | 2 周 | Vulkan 离屏后端、着色器、IBL、材质球、`sbp render`、golden image 测试 | 512²/64spp 在 H-A 上 ≤ 120 ms；PNG 可解码；重复渲染哈希一致 |
| **M3 批量引擎** | 1 周 | `BatchEngine`、worker 池、续跑、进度、`sbp batch` | 1000 套全部产出结果条目；单套失败不影响其余；续跑跳过率 100% |
| **M4 绑定与 MCP** | 1 周 | pybind11 模块、wheel、pytest、MCP 7 工具、schema 校验 | `import sbp` 冒烟通过；MCP Inspector 全工具调用成功；参数越界返回结构化错误 |
| **M5 基准与调优** | 1 周 | 微/端到端基准、基线 JSON、跨平台一致性报告、CI 性能门禁 | 全部预算达标；跨平台 PSNR ≥ 40 dB；CI 门禁 ±10% 生效 |
| **M6 发布** | 0.5 周 | 文档定稿、打包（zip/wheel）、v0.1.0 tag、示例素材 | 从零环境按 README 5 分钟内出图；发布检查清单全绿 |

里程碑依赖：M2 依赖 M1 的 `MaterialSet`；M3 依赖 M2 后端；M4 依赖 M1+M2 的稳定 API；M5 依赖全部。

### 10.1 关键路径与并行边界

```
M0 ─> M1 ──┬─> M2 ─> M3 ─┐
           │              ├─> M5 ─> M6
           └─> M4(绑定骨架，M2 完成后补渲染绑定) ─┘
```

- M1 与 M2 的着色器/几何部分可并行（接口已冻结）。
- M4 的 MCP 工具定义可在 M1 后先行落地，渲染工具待 M2。
- 任何阶段若识别准确率或渲染预算未达标，**不进入下一阶段**，先修复。

---

## 11. 验收标准

### 11.1 功能性

| ID | 验收项 | 判定方式 |
|----|--------|---------|
| A1 | 五类命名形态识别 | 语料中 PascalCase / `<asset>_<map>_<res>` / UE 单字母 / 分隔符混用 / 中文 各 50 套，逐角色比对，准确率 ≥ 95%，误报率 ≤ 2% |
| A2 | 打包图拆分 | `arm/orm/rma` 正确拆为 AO/Roughness/Metallic 三条绑定且通道正确，20 例全对 |
| A3 | 法线约定 | `_dx/_directx` → `directx`；`_gl/_ogl` 或无标记 → `opengl`，20 例全对 |
| A4 | 侧车往返 | 写→读→再写，JSON 语义等价且字段顺序稳定；`schema_version` 升级路径有测试 |
| A5 | 缓存有效性 | 修改任一贴图 mtime/size → 自动重识别；未修改 → 命中且耗时 ≤ 0.3 ms/套 |
| A6 | 单图渲染 | 无贴图的纯色材质也能出图（标量回退），退出码 0 |
| A7 | 批量隔离 | 注入 1 个损坏贴图与 1 个缺目录，其余 998 套全部成功 |
| A8 | 后端降级 | 用环境变量强制禁用 GPU → 自动走 CPU，`fell_back=true` 且出图 |
| A9 | Python/MCP 等价 | 同一输入下三入口产出的 `material_set` 字段一致（JSON diff 为空） |
| A10 | 确定性 | 相同输入连续 10 次渲染，PNG 像素 SHA256 完全一致 |

### 11.2 非功能性预算

参考硬件：H-A = Apple M2 Pro/16 GB；H-B = i7-12700 + RTX 3060 12 GB；H-C = CI 4 vCPU（无 GPU）。

| 指标 | 预算 | 硬件 | 判定 |
|------|------|------|------|
| 冷启动 → 首图 | ≤ 2.0 s | H-A / H-B | 含驱动初始化与 HDRI 上传 |
| 单图稳态（512², 64 spp, 6×2K） | ≤ 120 ms / ≤ 80 ms | H-A / H-B | p95，连续 30 次 |
| CPU 回退（256², 32 spp） | ≤ 1.5 s | H-C | p95 |
| 检测（冷，含 IO） | ≤ 3 ms/套 | H-A | p95，200 套语料 |
| 检测（侧车命中） | ≤ 0.3 ms/套 | H-A | 仅 stat + JSON 解析 |
| 批量吞吐（512², 4 worker） | ≥ 10 图/s | H-B | 1000 套总耗时 ≤ 100 s |
| 峰值常驻内存 | ≤ 512 MB | H-C | 检测 1000 套场景 |
| 峰值显存 | ≤ 1.2 GB | H-B | 2K×6 + 512² 目标 |
| 精简版单文件 | ≤ 800 KB | 两平台 | MinSizeRel + strip，无 EXR |
| 完整版二进制 | ≤ 2 MB | 两平台 | 不含 EXR dylib（该依赖单列 6.7 MB） |
| 额外运行时依赖 | 0（精简）/ 可选（完整） | 两平台 | 见 ADR 0003 |
| 跨平台一致性 | PSNR ≥ 40 dB | H-A vs H-B | 同材质同参数，golden 对比 |

注：以上为**立项预算**，M5 以实测数据校准；若实测偏差 > 20%，需在 M5 报告里给出取舍结论（降 spp / 降分辨率 / 改预过滤策略），不得静默放宽。

已测参考值（M2/M3 期，Apple M4 + Metal，`stats.gpu_ms` 中位数）：

| 指标 | 预算 | 实测 | 结论 |
|------|------|------|------|
| 单图稳态 512²/64spp | ≤ 120 ms | 17.9 ms | 6.7× 余量 |
| 单图 512²/16spp | — | 7.8 ms | 默认配置 |
| 单图 1024²/32spp | — | 19.1 ms | 等效采样量与 64spp@512² 相同 |
| CPU 回退 256²/32spp | ≤ 1.5 s | 29 ms | 墙钟含解码 |
| 批量吞吐 1000 套 | ≥ 10 图/s | 96 图/s（64px 贴图）；58 图/s（512px 贴图） | H-B 预算按 512²/4worker 定义 |
| 峰值常驻内存（1000 套检测+渲染） | ≤ 512 MB | 43 MB（64px 贴图）/ 102 MB（512px 贴图） | — |
| 精简版单文件 | ≤ 800 KB | 683 KB | 0 个非系统 dylib |
| 完整版二进制 | ≤ 2 MB | 1.1 MB（+ OpenEXR 6.7 MB，可选） | — |

M5 需在 H-B（RTX 3060）与 H-C（CI 4 vCPU）上补齐跨平台行；本表数据来自 Apple M4，仅代表 macOS 路径。

---

## 12. 性能测试方案（摘要，详见 `docs/BENCHMARK_PLAN.md`）

### 12.1 分层

| 层 | 工具 | 度量 | 频率 |
|----|------|------|------|
| 微基准 | Google Benchmark | 检测单函数、JSON 解析、指纹计算、纹理解码 | 每次 PR（CPU 部分） |
| 端到端 | `bench/e2e/run_bench.py` + `hyperfine` | CLI 冷/热、单图、批量、扩展性 | 每晚 + 发版前 |
| GPU 内视 | 时间戳查询 + RenderDoc / Xcode GPU Capture | 各 pass 耗时、带宽、占用 | M2 调优期 |
| 资源 | `getrusage` / `GetProcessMemoryInfo` / Vulkan 内存统计 | RSS、VRAM 峰值 | 端到端附带 |

### 12.2 场景矩阵

- **S1 冷检测**：1 套 / 100 套 / 1000 套，无侧车。
- **S2 热检测**：同上，侧车命中（验证 G3）。
- **S3 分辨率扫描**：256² / 512² / 1024²，固定 64 spp。
- **S4 采样扫描**：8/16/32/64/128 spp，与 512 spp 参考图算 SSIM（定默认值）。
- **S5 批量规模**：10 / 100 / 1000 套，4 worker，测吞吐与内存斜率。
- **S6 并发扫描**：1/2/4/8 worker，验证显存上限与超线性回退。
- **S7 贴图规模**：1K / 2K / 4K × 6 张，测上传与显存。

### 12.3 方法学

- 每项 ≥ 30 次，丢弃前 3 次预热；报告 P50/P95/σ，不只报均值。
- 基线以 JSON 落在 `bench/baseline/<platform>.json`，CI 门禁：P95 退化 > 10% 即失败。
- 对照基线（证明"轻量快速"）：同机对比 Blender `--background --render-frame`、`pyrender` 单图耗时与安装体积。
- 结果必须注明硬件、驱动版本、贴图集哈希，保证可复现。

---

## 13. 风险与缓解

| 风险 | 影响 | 概率 | 缓解 |
|------|------|------|------|
| MoltenVK 在 macOS 上的驱动差异导致图差异 | 跨平台一致性不达标 | 中 | golden 测试 + PSNR 门禁；差异集中在预过滤时改用 CPU 预算 mip |
| `std::regex` 回溯导致检测超时 | 3 ms/套预算失效 | 中 | 热路径用 token 哈希，正则仅作结构层且带超时；M5 评估换 RE2 |
| 打包图通道顺序因命名而异 | 粗糙度/金属度错位 | 高 | `arm`/`orm`/`rma`/`mrao` 各自声明通道顺序；解码期按 `channel_mask` 采样；语料覆盖 |
| 4K 贴图显存超预算 | 批量 OOM | 中 | 默认 2K 上限 + 上传前降采样；`max_in_flight` 限流 |
| 侧车被手工改坏 | 渲染异常 | 中 | 读取做 schema 校验；非法则降级为重新识别并备份原文件为 `.bak` |
| 中文/Unicode 路径 | 文件扫描失败 | 中 | 统一用 `std::filesystem::path`；Windows 侧 `u8path` + 短路径回退测试 |
| CI 无 GPU | 渲染测试无法覆盖 | 高 | CPU 后端跑功能测试；GPU 用夜间自托管 runner |
| 二进制体积超标（MoltenVK 动态库） | 超出 12 MB | 中 | 动态链接 + 按需打包；必要时提供 `-DSBP_ENABLE_VULKAN=OFF` 精简版 |

---

## 14. 后续可扩展点（不在本期范围）

1. `render.metal` / `render.d3d12` 原生后端（`IRenderBackend` 已预留，接口不需改动）。
2. 与 MiniDCC 的材质节点编辑器对接：`MaterialSet` 直接映射为 MaterialX `standard_surface` 输入。
3. 视频序列 / 转台动画输出（多帧批量，复用 `BatchEngine`）。
4. 分布式批量（远程 worker 池，`BatchSpec` 已支持 `output_dir` 与续跑）。
