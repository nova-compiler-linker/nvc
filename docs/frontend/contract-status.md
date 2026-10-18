# AST 交接现状

前端输出类型为 `nova::ast::v1::TranslationUnit`，定义于
[前端 Contract 头文件](../../include/nova/Contract/NovaAST.h)。中端当前消费自身
[TypedAST.h](../../include/nvc/lowering/TypedAST.h) 中的数据结构。
本轮仅合并仓库与构建入口，尚未实现两者之间的适配或端到端联调。

交接设计只维护 [单文件契约](../middle-end/Nova-AST交接契约-单文件版.md)。
前端分支根目录的契约副本已移除，原文仍保存在提交
`0d63a7798144ffab1c4fff4c6c44663b4bc94a26` 中；中端契约基线来自
`40b0b497ae8f64ffc92efcbbbb052dccdba77449`。

两份设计文档的差异集中于以下实现状态描述，未在本次合并中更改任何接口：

- 中端补充了目标 profile、IR 交付责任，以及 TypedAST 头文件的 schema 一致性检查。
- 省长度数组、字符串视图、任务帧和借用结果由“后续 ABI 设计”更新为中端 Runtime ABI v1 的定义及调用；生产 Runtime 仍需联合验收。
- trap 桥接、退出约定及公共诊断 ID 补充了中端实现状态。
- 未决问题表和 lowering 入口的说明反映了中端当前实现，不表示双方接口已经冻结。

[前端交付说明](handoff.md) 描述前端实际输出；[中端 lowering 说明](../middle-end/lowering.md)
描述中端现状。后续需单独核对类型、字段、ID、借用事实及错误协议。
