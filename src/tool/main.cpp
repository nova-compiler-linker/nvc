// nvc-frontend: Nova 前端驱动程序。
//
// 用法:
//   nvc-frontend [选项] <file1.nova> [file2.nova ...]
//
// 选项:
//   --package=<name>     包名（默认 main）
//   --dump               成功时输出契约 AST 文本转储
//   --diagnostics-only   只输出诊断
//
// 退出码: 0 成功；1 编译错误；2 用法/IO 错误。
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "nova/Frontend.h"
#include "nova/Lower/Emitter.h"

int main(int argc, char** argv) {
  nova::FrontendOptions opts;
  std::vector<std::string> inputs;
  bool dump = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg.rfind("--package=", 0) == 0) {
      opts.packageName = arg.substr(strlen("--package="));
    } else if (arg == "--dump") {
      dump = true;
    } else if (arg == "--diagnostics-only") {
      dump = false;
    } else if (arg == "--help" || arg == "-h") {
      std::cout << "usage: nvc-frontend [--package=<name>] [--dump] <file.nova>...\n";
      return 0;
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "nvc-frontend: unknown option '" << arg << "'\n";
      return 2;
    } else {
      inputs.push_back(arg);
    }
  }
  if (inputs.empty()) {
    std::cerr << "nvc-frontend: no input files\n";
    return 2;
  }
  opts.inputFiles = inputs;

  nova::FrontendResult result = nova::compileFrontend(opts);

  for (const std::string& line : result.renderedDiagnostics) {
    std::cerr << line << std::endl;
  }

  if (!result.success) {
    return 1;
  }
  if (dump) {
    std::string out;
    nova::dumpTranslationUnit(*result.translationUnit, out);
    std::cout << out;
  }
  return 0;
}
