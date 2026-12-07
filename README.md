# ShaderBallPreview

轻量级 PBR 材质球预览图生成器。扫描贴图库 → 识别 PBR 套图 → GPU 渲染 → 批量出图。

C++23 实现，覆盖 Windows 与 macOS，提供 CLI、Python 绑定与 MCP 接口。

---

## 状态

**M0（仓库与契约基线）已完成**：目录结构、CMake/Presets、CI、公共 API 契约、命名 profile 草案、CLI 参数面。

当前 `sbp detect / render / batch` 返回退出码 `3`（未接线），属预期行为；命令面已冻结，供后续模块与集成测试对齐。

| 里程碑 | 内容 | 状态 |
|--------|------|------|
| M0 | 仓库骨架、构建、CI、API 契约 | ✅ |
| M1 | 识别内核 + `.pbr.json` 侧车 + `sbp detect` | 计划中 |
| M2 | Vulkan 离屏后端 + 着色器 + `sbp render` | 计划中 |
| M3 | 批量引擎 + 续跑 + `sbp batch` | 计划中 |
| M4 | Python 绑定 + MCP 工具 | 计划中 |
| M5 | 基准测试与性能门禁 | 计划中 |
| M6 | 打包与 v0.1.0 发布 | 计划中 |

---

## 构建

前置：CMake ≥ 3.25、Ninja、C++23 编译器（AppleClang 15+ / MSVC 19.38+）。

```bash
cmake --preset macos-release          # 或 windows-msvc-release
cmake --build --preset macos-release
ctest --test-dir out/build/macos-release --output-on-failure
./out/build/macos-release/bin/sbp version
```

无 Ninja 时可回退：

```bash
cmake -S . -B out/verify -DCMAKE_BUILD_TYPE=Release && cmake --build out/verify -j
```

### 构建开关

| 选项 | 默认 | 说明 |
|------|------|------|
| `SBP_BUILD_CLI` | ON | 生成 `sbp` 可执行体 |
| `SBP_BUILD_TESTS` | ON | 单元与集成测试 |
| `SBP_ENABLE_VULKAN` | OFF | 启用 GPU 后端（M2 起生效） |
| `SBP_BUILD_PYTHON` | OFF | pybind11 模块（M4） |
| `SBP_BUILD_MCP` | OFF | MCP stdio 服务器（M4） |
| `SBP_BUILD_BENCH` | OFF | 基准测试目标（M5） |
| `SBP_WERROR` | OFF | 警告即错误（CI 开启） |

---

## 用法（目标接口）

```bash
# 识别并写出 .pbr.json 侧车
sbp detect libs/ --profile polyhaven

# 渲染单张材质球
sbp render libs/rock_boulder_02 --out preview.png --width 512 --spp 64

# 批量渲染
sbp batch libs/ --out renders/ --width 512 --workers 4

# 查看可用后端
sbp backends
```

Python：

```python
import sbp
sets = sbp.detect("libs/", profiles=["polyhaven", "fab"])
sbp.render(sets[0], out="preview.png")
report = sbp.render_many("libs/", out_dir="renders/", workers=4)
```

MCP：`sbp_mcp` 以 stdio JSON-RPC 暴露 `sbp_detect_materials`、`sbp_render_preview`、`sbp_batch_render` 等 7 个工具，详见开发计划 §9。

---

## 支持的命名方言

| profile | 典型形态 | 打包图 |
|---------|---------|--------|
| `gsg` | `Concrete_Wall_BaseColor.png` | 无 |
| `polyhaven` | `rock_boulder_02_diff_4k.jpg` | `arm`（R=AO,G=Rough,B=Metal） |
| `fab` | `T_Rock_Moss_BC_4K.png` | `orm` / `rma` |
| `polygon` | `brick_wall_02-basecolor-2K.jpg` | 无 |
| `generic` | 任意布局，仅尾 token 匹配 | 无 |

方言是数据而非代码：修改 `profiles/*.json` 即生效，无需重新编译。

---

## 目录

```
include/sbp/     公共头文件（唯一对外契约）
src/             实现：core / pbr / render / batch / mcp / cli
profiles/        命名方言规则（JSON）
shaders/glsl/    渲染着色器
bindings/python/ pybind11 模块与打包配置
tests/           单元、集成、标注语料
bench/           微基准、端到端脚本、性能基线
docs/            开发计划、识别规范、基准方案、ADR
```

---

## 文档

- [开发计划](docs/DEVELOPMENT_PLAN.md) — 范围、模块划分、里程碑、验收标准、性能预算
- [PBR 命名与识别算法](docs/PBR_RECOGNITION.md) — 角色映射、别名表、置信度、语料与指标
- [性能基准方案](docs/BENCHMARK_PLAN.md) — 场景矩阵、度量方法、门禁与对照实验
- [ADR 0001：渲染后端](docs/adr/0001-render-backend.md)

---

## 许可

MIT（待补 `LICENSE` 文件）。
