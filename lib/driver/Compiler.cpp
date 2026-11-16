#include "nvc/driver/Compiler.h"

namespace nvc::driver {
diagnostics::Result<Compilation> compile(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& options, const std::vector<std::string>& passes,
    const std::optional<std::string>& primaryModule) {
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
  if(primaryModule) {
    auto& unit=*result.translationUnit;
    std::vector<nova::ast::v1::ModuleId> selected;
    for(auto id:unit.primary_modules) {
      const auto& module=unit.modules.at(id.value-1);
      if(module.module_name==*primaryModule || module.package_name+"::"+module.module_name==*primaryModule)selected.push_back(id);
    }
    if(selected.size()!=1) {
      diagnostics::Registry registry;
      return diagnostics::Failure((diagnostics::DiagnosticBuilder(registry.get("lowering_invalid_ast"))<<"primary module must name exactly one source module").build());
    }
    unit.primary_modules=std::move(selected);
  }
  auto artifact = lowering::compile(*result.translationUnit, options, passes);
  if (!artifact) return std::move(artifact.error());
  return Compilation{std::move(artifact.value()), std::move(result.renderedDiagnostics)};
}
} // namespace nvc::driver
