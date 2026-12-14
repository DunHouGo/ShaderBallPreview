# 文档索引

## 使用 ShaderBallPreview

- [项目首页（英文）](../README.md)和[简体中文版](../README.zh.md)均包含效果图、下载入口和第一张预览图的生成命令。
- [便携包说明](PORTABLE.md)随 ZIP 一起分发，介绍解压、启动及 DWAA/DWAB 限制。
- [木地板示例](../examples/README.md)展示一套真实材质如何从贴图识别到渲染出图。
- [使用手册](USAGE.md)涵盖 CLI、批量续跑、编辑器、预设和[启用 OpenEXR](USAGE.md#启用-exr)。
- [PBR 命名规范与识别算法](PBR_RECOGNITION.md)介绍贴图角色、通道和侧车格式。

## 开发与发布

- [开发指南](../CONTRIBUTING.md)列出平台工具链、构建选项、源码入口与测试方法。
- [发布指南](RELEASING.md)介绍版本号、便携包验证和 GitHub Release 上传流程。
- [MIT 许可证](../LICENSE)和[第三方声明](../THIRD_PARTY_NOTICES.md)列出代码与示例素材的许可信息。

## 设计与历史记录

以下文档记录当时的决策、测量和计划。当前可用功能以使用手册和构建预设为准。

- [开发计划](DEVELOPMENT_PLAN.md)、[性能基准测试方案](BENCHMARK_PLAN.md)、[M2 / M3 完成报告](M2_M3_REPORT.md)
- ADR 0001 [早期 Vulkan 选型](adr/0001-render-backend.md)
- ADR 0002 [Metal 后端与运行时编译](adr/0002-metal-backend.md)
- ADR 0003 [轻量产物与依赖取舍](adr/0003-lightweight-artifact.md)
- ADR 0004 [Rust 改写评估](adr/0004-rust-rewrite-assessment.md)
- ADR 0005 [Direct3D 12 后端](adr/0005-d3d12-backend.md)
