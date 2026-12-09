#include "nvc/lowering/Pipeline.h"
#include "nvc/middle/PassManager.h"
#include <exception>
#include <utility>

namespace nvc::lowering {
diagnostics::Result<BackendArtifact> compile(const nova::ast::v1::TranslationUnit& input,
                                              const LoweringOptions& options,
                                              const std::vector<std::string>& passes) {
  LoweringOptions lowerOptions = options;
  // The delivery verifier below validates the final module; avoid a second
  // full verification immediately before the pass pipeline.
  lowerOptions.verify_lowering_output = false;
  auto lowered=lower(input,lowerOptions);
  if(!lowered){lowered.error().addContext({"stage","lowering",{}});return std::move(lowered.error());}
  std::string abi;
  if(options.abi_record) {
    auto record=emitAbiDeclarations(input,lowered.value(),*options.abi_record);
    if(!record)return std::move(record.error());
    abi=std::move(record.value());
  }
  diagnostics::Registry registry;
  diagnostics::PipelineBuilder pipeline(registry);
  middle::PassManager manager;
  manager.setVerifyEachPass(options.verify_each_pass);
  middle::PipelineResult pass_result;
  try {for(const auto& name:passes)manager.add(name);}
  catch(const std::exception& e){return diagnostics::Failure((diagnostics::DiagnosticBuilder(registry.get("lowering_invalid_ast"))<<e.what()).build());}
  std::vector<std::string> exports;
  for(const auto& function:lowered.value().module->functions())if(function->linkage()==ir::Linkage::External&&!function->isDeclaration())exports.push_back(function->name());
  for(const auto& global:lowered.value().module->globals())if(global->linkage()==ir::Linkage::External&&global->hasInitializer())exports.push_back(global->name());
  manager.setExportedSymbols(std::move(exports));
  pipeline.addLegacyStage("middle-end-passes",[&]{pass_result=manager.run(*lowered.value().module);});
  auto status=pipeline.run();if(!status)return std::move(status.error());
  auto ir=emitBackendIR(*lowered.value().module,!pass_result.output_verified);
  if(!ir){ir.error().addContext({"stage","backend-delivery",{}});return std::move(ir.error());}
  auto ir_text=std::move(ir.value());
  auto manifest=emitBackendManifest(lowered.value(),&ir_text);
  return BackendArtifact{std::move(ir_text),std::move(manifest),std::move(abi)};
}
} // namespace nvc::lowering
