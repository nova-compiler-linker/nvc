#pragma once
#include "llvm/Support/Error.h"
namespace llvm {
class Module;
class raw_pwrite_stream;
}
namespace nova::backend {
struct CodeGenOptions;
namespace native {
llvm::Error emit(const llvm::Module &module, llvm::raw_pwrite_stream &out,
                 const CodeGenOptions &options);
}
}
