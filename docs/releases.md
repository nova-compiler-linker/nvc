# NVC 二进制发布与 CI

发布包按编译器运行的平台区分：

| 下载包后缀 | 运行平台 | CPU |
|---|---|---|
| `ubuntu-24.04-x86_64.tar.gz` | Ubuntu 24.04 或兼容的更新系统 | x86-64 |
| `macos-arm64.tar.gz` | macOS 15 或更新版本 | Apple Silicon |
| `windows-x86_64.zip` | Windows 10/11、Windows Server 2022 | x86-64 |

macOS 包目前未签名、未公证；尚未提供 Intel Mac 包。Windows 编译器使用 ClangCL 和静态 MSVC Runtime。Ubuntu 包依赖系统 glibc、libstdc++，不承诺兼容旧于 Ubuntu 24.04 的系统。

## 包内内容与使用

解压后有 `bin/nvc`、`bin/nvc-frontend`（Windows 为 `.exe`）、manifest 桥接脚本、诊断语言包、示例、许可证和 `build-info.json`。后者记录精确源码提交、平台和二进制 SHA-256；下载旁的 `.sha256` 校验整个压缩包。

在解压目录运行（Windows PowerShell 将可执行文件改成 `.\bin\nvc.exe`）：

```sh
./bin/nvc --help
./bin/nvc --target x86_64-unknown-linux-gnu --entrypoint \
  --manifest smoke.json -o smoke.ll examples/smoke.nova
```

三个包都包含独立运行的前端、中端及统一驱动，输出已校验的 LLVM 18 IR 和交付 manifest，不依赖安装 LLVM。当前唯一代码生成目标为 `x86_64-unknown-linux-gnu`；运行在 macOS/Windows 不代表支持生成 Mach-O/PE 或本机可执行文件。

LLVM 18 后端未包含在这些包内，需从同一提交的 `backend/` 单独构建，并安装相应 LLVM 18 开发库。桥接脚本需要 Python 3：

```sh
python3 bin/backend_bridge.py --backend /path/to/nova-llvm-backend \
  --input smoke.ll --manifest smoke.json --output smoke.s --emit asm
```

生产 Nova Runtime 尚未提供，测试中的 RuntimeFixture 只是测试替身；发布包不宣称可链接任意 Nova 程序为完整应用。

## 自动验证

`CI` 在 main 推送、面向 main 的 PR 和手动触发时运行：

- Ubuntu、Apple Silicon macOS、Windows 分别 Release 构建并运行全部不依赖外部 LLVM 的测试；压缩包解压后，从独立临时目录验证真实 Nova 源码编译、manifest 指纹及错误源码拒绝。
- Ubuntu 上分别以 Debug、Release 构建，使用独立 Clang 22 宿主工具链和 LLVM 18 后端；完整运行五组后端测试及源码到汇编、ELF 和实际执行的交付测试。
- 真实 Nova 源码到 LLVM 18 汇编的 benchmark：先验证正确性，再预热、采样，上传源码、汇编、对象、反汇编及结果 JSON。共享 runner 的耗时只记录，不作性能回退阈值。
- 全项目 AddressSanitizer、UndefinedBehaviorSanitizer 和泄漏检查；项目文档相对链接、视觉资产清单及 SVG/PNG 尺寸校验。

宿主编译器与 LLVM 18 后端版本分别报告。三个宿主的编译器版本由 runner 镜像提供，Linux 端到端及 sanitizer 额外固定 Clang 22。日志和包可在对应 Actions 页面下载；普通构建包保留 14 天。源码发布记录通过 Release 永久保存。

## 正式发布

只有版本标签 `v数字.数字.数字` 或带预发布后缀的标签触发 `Release`。标签提交必须已包含在远端 main；发布前重新执行整个 CI。全部通过后自动发布三个压缩包和三个校验文件，并关联源码标签。带 `-alpha`、`-beta` 等后缀的版本会标记为 GitHub prerelease，避免将当前开发状态标为稳定版。

发布工作流不覆盖已有 Release。仅发布步骤拥有仓库写权限，PR 和普通 CI 只读；第三方 Actions 固定到提交哈希。构建、测试不需要自定义 secret。维护者创建新标签应使用正常的新版本号，不改写历史标签。
