#include "nvc/driver/Compiler.h"

namespace nvc::driver {
diagnostics::Result<Compilation> compile(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& options, const std::vector<std::string>& passes) {
  auto result = nova::compileFrontend(frontend);
  if (!result.success || !result.translationUnit) {
    diagnostics::Registry registry;
    std::vector<diagnostics::Diagnostic> messages;
    for (const auto& message : result.renderedDiagnostics)
      messages.push_back((diagnostics::DiagnosticBuilder(registry.get("external_failure")) << message).build());
    if (messages.empty())
      messages.push_back((diagnostics::DiagnosticBuilder(registry.get("external_failure")) << "frontend did not produce a Typed AST").build());
    diagnostics::Failure failure(std::move(messages));
    failure.addContext({"stage", "frontend", {}});
    return failure;
  }
  auto artifact = lowering::compile(*result.translationUnit, options, passes);
  if (!artifact) return std::move(artifact.error());
  return Compilation{std::move(artifact.value()), std::move(result.renderedDiagnostics)};
}
} // namespace nvc::driver
