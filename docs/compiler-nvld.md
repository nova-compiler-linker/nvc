# NVC 与 NVLD 的对象交接

`nvc --target x86_64-unknown-linux-gnu --package demo --primary-module app --entrypoint --abi-declarations app.abi.json --abi-package-origin local:demo --abi-package-version 1.0.0 -o app.ll app.nova helper.nova` 从真实 Typed AST 和完成 lowering 的物理 ABI 生成语义声明；在 Pass 删除无用原型之前冻结，保留影响代码生成的布局依赖。最终 IR 仍须通过优化和交付校验，公共导出签名受 Pass 管线保护。一个对象对应一个已有 primary module；未选模块仍参与语义分析，但以导入处理。多主模块时必须显式选择；不从文件顺序猜对象身份。

包来源与版本必须显式提供。`--entrypoint` 生成 C `main` adapter，并在 ABI 模式导出对应 Nova 入口。普通 IR 模式保持原行为。声明记录实际函数 physical signature、存储、冻结类布局、继承、槽位和跨模块 allocation／field／virtual／direct uses。源码位置使用 NVLD 要求的 UTF-8 标量列；不改变 NVC 自身诊断的字节列。目标最低 OS／libc 固定为当前 GNU profile 的 4.19／2.36，Runtime 为 v1；不是从宿主探测。

LLVM 后端将 IR 生成 ELF 对象。随后使用 `nvld-object-bind --declarations --runtime-interface runtime-interface.json app.o app.abi.json app.bound.o` 计算 JCS 摘要并附加 `.nova.abi`。NVC 不链接 NVLD 或 LLVM 库。Runtime 需求来自实际 IR 调用签名，须与从共享 `nvc/runtime/ABI.h` 和真实 Runtime 归档生成的显式接口匹配。编译器不冒充 Native C 类型契约的生产者。

`compiler.abi-records` 覆盖真实多模块源码、类布局与 uses、Runtime 签名、入口和错误路径。NVLD 完整链接仍负责检查全程序入口、当前选中提供者和 SDK。生成与链接 Linux ELF 的检查不等同于已在 Linux 执行。

## 直接生成可执行文件

```sh
nvc --emit=exe --target x86_64-unknown-linux-gnu --package demo \
  --abi-package-origin local:demo --abi-package-version 1.0.0 \
  --backend /tools/nova-llvm-backend \
  --nvld-object-bind /tools/nvld-object-bind \
  --nvld-compiler-link /tools/nvld-compiler-link \
  --sdk /sdk/sdk.json --runtime-interface /sdk/runtime-interface.json \
  -o app app.nova helper.nova
```

一次语义分析后按已有 primary modules 分别 lowering，只有含 Nova main 的模块生成 adapter；所有模块以 application 对象交给 NVLD。其他受管包用 `--link-package OBJ`，纯原生辅助对象用 `--link-native OBJ`，重复选项保持顺序。工具、SDK 和 Runtime 接口路径必须显式给定，不搜索宿主编译器或隐式改用系统链接器。

POSIX 宿主通过参数数组启动子进程，不经 shell。每次创建 0700 私有目录，默认结束后删除；`--save-temps NEW_DIR` 保留 IR、manifest、ABI 草稿、对象及每步机器响应，目录必须不存在，避免覆盖旧构建。后端／绑定失败保留旧可执行文件；主产物由 NVLD 原子发布。输出、map、trace 不得覆盖源文件、显式 SDK／Runtime 接口、工具或附加输入。Windows 进程驱动仍待发行阶段适配。

`--link-cache-directory DIR`、`--link-map FILE`、`--link-trace FILE` 转交 NVLD。默认每次使用新私有目录，N2 的输入路径见证会使跨次源码驱动的缓存失效。指定 `--build-directory DIR` 可保留稳定对象路径，配合 `--link-cache-directory` 让后续调用验证并复用解析；真实 math 程序已检查命中。目录必须由当前用户拥有、权限为 0700，拒绝目录符号链接和不安全锁文件，并以独占非阻塞锁拒绝并发写入。每次仍完整编译源码，在私有子目录绑定全部对象成功后，先由 NVLD 对完整 SDK／CRT／归档快照验证待写路径，再原子替换稳定对象并正式链接；不会复用旧编译结果。该选项与 `--save-temps` 互斥，稳定对象不得覆盖源码、SDK、附加输入或最终产品。完整 N3 配置使用 NVLD 请求协议。

`compiler.toolchain` 使用明确标注的子进程替身检查参数、模块拆分、错误传播和旧主产物保留；真实联调另以 LLVM 18 后端、实际 Runtime 与 GNU SDK 完成跨目标链接，不能据此宣称 Linux 执行已经完成。
