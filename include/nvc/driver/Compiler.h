#pragma once
#include "nova/Frontend.h"
#include "nvc/lowering/Pipeline.h"

namespace nvc::driver {
struct Compilation {
  lowering::BackendArtifact artifact;
  std::vector<std::string> frontend_diagnostics;
};
// Source files -> checked Typed AST -> optimized, verified LLVM IR + manifest.
// No backend or Runtime is linked; target and pass selection remain explicit.
diagnostics::Result<Compilation> compile(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& lowering, const std::vector<std::string>& passes = {},
    const std::optional<std::string>& primaryModule = {});
struct ModuleCompilation {
  std::string module;
  lowering::BackendArtifact artifact;
};
struct CompilationBatch {
  std::vector<ModuleCompilation> modules;
  std::vector<std::string> frontend_diagnostics;
};
// Analyze once, lower each selected existing primary module independently.
diagnostics::Result<CompilationBatch> compileModules(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& lowering, const std::vector<std::string>& passes = {},
    const std::optional<std::string>& primaryModule = {});
} // namespace nvc::driver
