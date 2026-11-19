#include "nvc/driver/Compiler.h"

namespace nvc::driver {
namespace {
diagnostics::Result<nova::FrontendResult> analyze(const nova::FrontendOptions& frontend,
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
  return result;
}
} // namespace
diagnostics::Result<CompilationBatch> compileModules(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& options, const std::vector<std::string>& passes,
    const std::optional<std::string>& primaryModule) {
  auto result=analyze(frontend,primaryModule);
  if(!result)return std::move(result.error());
  auto& unit=*result.value().translationUnit;
  const auto modules=unit.primary_modules;
  CompilationBatch batch;
  batch.frontend_diagnostics=std::move(result.value().renderedDiagnostics);
  for(auto id:modules) {
    unit.primary_modules={id};
    auto selectedOptions=options;
    bool hasMain=false;
    for(const auto& d:unit.declarations)
      if(d.module.value==id.value && !d.owner_class && d.name=="main" && std::holds_alternative<nova::ast::v1::FunctionDecl>(d.payload))hasMain=true;
    selectedOptions.emit_entrypoint=options.emit_entrypoint && hasMain;
    auto artifact=lowering::compile(unit,selectedOptions,passes);
    if(!artifact)return std::move(artifact.error());
    batch.modules.push_back({unit.modules.at(id.value-1).module_name,std::move(artifact.value())});
  }
  return batch;
}
diagnostics::Result<Compilation> compile(const nova::FrontendOptions& frontend,
    const lowering::LoweringOptions& options, const std::vector<std::string>& passes,
    const std::optional<std::string>& primaryModule) {
  auto result=analyze(frontend,primaryModule);
  if(!result)return std::move(result.error());
  auto artifact = lowering::compile(*result.value().translationUnit, options, passes);
  if (!artifact) return std::move(artifact.error());
  return Compilation{std::move(artifact.value()), std::move(result.value().renderedDiagnostics)};
}
} // namespace nvc::driver
