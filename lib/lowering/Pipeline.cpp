#include "nvc/lowering/Pipeline.h"
#include "nvc/middle/PassManager.h"
#include <exception>

namespace nvc::lowering {
diagnostics::Result<BackendArtifact> compile(const nova::ast::v1::TranslationUnit& input,
                                              const LoweringOptions& options,
                                              const std::vector<std::string>& passes) {
  auto lowered=lower(input,options);
  if(!lowered){lowered.error().addContext({"stage","lowering",{}});return std::move(lowered.error());}
  diagnostics::Registry registry;
  diagnostics::PipelineBuilder pipeline(registry);
  middle::PassManager manager;
  try {for(const auto& name:passes)manager.add(name);}
  catch(const std::exception& e){return diagnostics::Failure((diagnostics::DiagnosticBuilder(registry.get("lowering_invalid_ast"))<<e.what()).build());}
  std::vector<std::string> exports;
  for(const auto& function:lowered.value().module->functions())if(function->linkage()==ir::Linkage::External&&!function->isDeclaration())exports.push_back(function->name());
  for(const auto& global:lowered.value().module->globals())if(global->linkage()==ir::Linkage::External&&global->hasInitializer())exports.push_back(global->name());
  manager.setExportedSymbols(std::move(exports));
  pipeline.addLegacyStage("middle-end-passes",[&]{(void)manager.run(*lowered.value().module);});
  auto status=pipeline.run();if(!status)return std::move(status.error());
  auto ir=emitBackendIR(*lowered.value().module);
  if(!ir){ir.error().addContext({"stage","backend-delivery",{}});return std::move(ir.error());}
  std::string abi;
  if(options.abi_record) {
    auto record=emitAbiDeclarations(input,lowered.value(),*options.abi_record);
    if(!record)return std::move(record.error());
    abi=std::move(record.value());
  }
  return BackendArtifact{std::move(ir.value()),emitBackendManifest(lowered.value()),std::move(abi)};
}
} // namespace nvc::lowering
