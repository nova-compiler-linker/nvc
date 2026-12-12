#pragma once

// Nova LLVM-18 code generation boundary; language lowering is upstream.
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/Error.h"

#include <string>

namespace llvm {
class Module;
class raw_pwrite_stream;
}

namespace nova::backend {

enum class Engine { LLVM, Native };
enum class OutputKind { Object, Assembly };
enum class RelocModel { Static, PIC };

struct CodeGenOptions {
  std::string triple = "x86_64-unknown-linux-gnu";
  std::string cpu = "generic";
  std::string features;
  llvm::CodeGenOptLevel opt_level = llvm::CodeGenOptLevel::None;
  RelocModel reloc_model = RelocModel::Static;
  OutputKind output_kind = OutputKind::Object;
  Engine engine = Engine::LLVM;
  std::string manifest_layout;
  std::string input_fingerprint;
  unsigned native_loop_weight = 4;
  unsigned native_frequency_weight = 16;
  bool native_trace = false;
};

// In-process LLVM IR entry point. Module is mutated by codegen and must outlive
// the call. Caller owns output stream and must handle/consume llvm::Error.
llvm::Error emitModule(llvm::Module &module, llvm::raw_pwrite_stream &output,
                       const CodeGenOptions &options = {});

// File sink with same-directory temporary file and atomic replacement on
// success. Existing output is preserved if codegen reports an error.
llvm::Error emitModuleToFile(llvm::Module &module, llvm::StringRef output_path,
                            const CodeGenOptions &options = {});

// .ll or .bc input file -> ELF .o or assembly .s. Parses into its own context.
llvm::Error compileIRFile(llvm::StringRef input_path, llvm::StringRef output_path,
                          const CodeGenOptions &options = {});

} // namespace nova::backend
