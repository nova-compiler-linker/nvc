# NVC 与 NVLD 的对象交接

`nvc --target x86_64-unknown-linux-gnu --package demo --primary-module app --entrypoint --abi-declarations app.abi.json --abi-package-origin local:demo --abi-package-version 1.0.0 -o app.ll app.nova helper.nova` 从真实 Typed AST 和通过 Pass 后的 IR 生成语义声明。一个对象对应一个已有 primary module；未选模块仍参与语义分析，但以导入处理。多主模块时必须显式选择；不从文件顺序猜对象身份。

包来源与版本必须显式提供。`--entrypoint` 生成 C `main` adapter，并在 ABI 模式导出对应 Nova 入口。普通 IR 模式保持原行为。声明记录实际函数 physical signature、存储、冻结类布局、继承、槽位和跨模块 allocation／field／virtual／direct uses。源码位置使用 NVLD 要求的 UTF-8 标量列；不改变 NVC 自身诊断的字节列。目标最低 OS／libc 固定为当前 GNU profile 的 4.19／2.36，Runtime 为 v1；不是从宿主探测。

LLVM 后端将 IR 生成 ELF 对象。随后使用 `nvld-object-bind --declarations --runtime-interface runtime-interface.json app.o app.abi.json app.bound.o` 计算 JCS 摘要并附加 `.nova.abi`。NVC 不链接 NVLD 或 LLVM 库。Runtime 需求来自实际 IR 调用签名，须与从共享 `nvc/runtime/ABI.h` 和真实 Runtime 归档生成的显式接口匹配。编译器不冒充 Native C 类型契约的生产者。

`compiler.abi-records` 覆盖真实多模块源码、类布局与 uses、Runtime 签名、入口和错误路径。NVLD 完整链接仍负责检查全程序入口、当前选中提供者和 SDK。生成与链接 Linux ELF 的检查不等同于已在 Linux 执行。
