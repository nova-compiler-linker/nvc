#include "nvc/diagnostics/MiddleEnd.h"

#include <stdexcept>

namespace nvc::diagnostics {
namespace {
const char* code(ir::VerificationCode value) {
  switch (value) {
  case ir::VerificationCode::EmptyDefinition: return id::ir_empty_definition;
  case ir::VerificationCode::MissingTerminator: return id::ir_missing_terminator;
  case ir::VerificationCode::TerminatorPosition: return id::ir_terminator_position;
  case ir::VerificationCode::OperandShape: return id::ir_operand_shape;
  case ir::VerificationCode::TypeMismatch: return id::ir_type_mismatch;
  case ir::VerificationCode::ForeignValue: return id::ir_foreign_value;
  case ir::VerificationCode::InvalidPhi: return id::ir_invalid_phi;
  case ir::VerificationCode::NotDominated: return id::ir_not_dominated;
  case ir::VerificationCode::UseDefMismatch: return id::ir_use_def_mismatch;
  case ir::VerificationCode::EntryPredecessor: return id::ir_entry_predecessor_category;
  }
  throw std::invalid_argument("unknown IR verification diagnostic code");
}
}
Diagnostic adaptVerification(const ir::VerificationDiagnostic& d, const Registry& registry,
                             const SourceManager& sources) {
  Position location;
  bool source_mismatch = false;
  if (d.instruction && d.instruction->sourceLocation()) {
    const auto& source = *d.instruction->sourceLocation();
    try { location = sources.external(source.file, source.line, source.column); }
    catch (const std::out_of_range&) {
      // Retain original coordinates, but do not display an unrelated source line.
      location = {source.file, source.line, source.column, {}, false};
      source_mismatch = true;
    }
  }
  const char* specific = nullptr;
#define NVC_VERIFIER_MESSAGE(symbol, text) if (d.message == text) specific = #symbol;
#include "nvc/diagnostics/VerifierMessages.def"
#undef NVC_VERIFIER_MESSAGE
  auto builder = DiagnosticBuilder(registry.get(specific ? specific : code(d.code)), std::move(location));
  if (!specific) builder << d.message;
  if (source_mismatch) builder.note(DiagnosticBuilder(registry.get("source_unavailable")).build());
  if (d.function) builder.context({"function", d.function->name(), {}});
  if (d.block && d.function) {
    const auto& blocks = d.function->blocks();
    for (std::size_t i = 0; i < blocks.size(); ++i)
      if (blocks[i].get() == d.block) { builder.context({"block", "bb" + std::to_string(i), {}}); break; }
  }
  return builder.build();
}
Result<void> verifyModule(const ir::Module& module, const Registry& registry, const SourceManager& sources) {
  std::vector<Diagnostic> diagnostics;
  for (const auto& diagnostic : ir::verify(module)) diagnostics.push_back(adaptVerification(diagnostic, registry, sources));
  if (diagnostics.empty()) return {};
  Failure failure(std::move(diagnostics));
  failure.addContext({"module", module.name(), {}});
  return failure;
}
void addMiddlePass(PipelineBuilder& pipeline, ir::Module& module, std::string name,
                   const Registry& registry, const SourceManager& sources,
                   std::optional<std::vector<std::string>> exports) {
  // Validate registration now, before modifying any module.
  middle::PassManager manager;
  manager.add(name);
  if (exports) manager.setExportedSymbols(std::move(*exports));
  pipeline.addStage(name, [&module, &registry, &sources, name, manager = std::move(manager)]() -> Result<void> {
    auto input = verifyModule(module, registry, sources);
    if (!input) { input.error().addContext({"pass", name, {}}); return input; }
    try { (void)manager.run(module); }
    catch (const std::bad_alloc&) { throw; }
    catch (const std::exception& error) {
      auto output = verifyModule(module, registry, sources);
      if (!output) { output.error().addContext({"pass", name, {}}); return output; }
      auto builder = DiagnosticBuilder(registry.get(id::unhandled_exception));
      builder << error.what();
      return Failure(builder.context({"pass", name, {}}).build());
    }
    return {};
  });
}
} // namespace nvc::diagnostics
