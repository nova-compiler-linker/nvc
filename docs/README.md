# 文档索引

- [CI 与三平台二进制发布](releases.md)：验证范围、下载包与当前目标限制。
- [语言规范](spec/README.md)：唯一语言实施规范来源。
- [前端交付说明](frontend/handoff.md)：实际输出、API、测试与限制。
- [统一编译入口与 AST 交接](frontend/contract-status.md)：共享类型、驱动与验收边界。
- [包管理器 `nvp` 设计](package-manager/design.md)：清单、锁文件、依赖解析、缓存、构建编排与 linker 边界。
- [包管理器首版状态](package-manager/implementation-status.md)：当前已实现与明确未实现范围。
- [中端构建与能力](middle-end/README.md)。
- [AST 单文件契约](middle-end/Nova-AST交接契约-单文件版.md)：派生接口草案。
- [Pass 范围](middle-end/passes.md)、[lowering](middle-end/lowering.md)、[Runtime ABI v1](middle-end/runtime-abi-v1.md)。
- [后端中文说明](backend/README.zh-CN.md)、[English](backend/README.md)。
- [公共诊断](diagnostics/README.md)、[基准](benchmarks/README.md)。
- [Nova 视觉识别与资产](brand/README.md)：SVG、PNG、深浅主题封面与使用规范；[本地预览页](brand/index.html)。

文档描述模块现状；接口未冻结、生产 Runtime 未接入、未运行的目标环境验收应分别标明。
开发过程与旧版说明通过 Git 历史查阅，不作为当前语言规范。
