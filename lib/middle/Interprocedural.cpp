#include "nvc/middle/Interprocedural.h"

namespace nvc::middle {
using namespace ir;
std::size_t inferFunctionAttributes(Module& module, ModuleAnalysisManager& analyses) {
  const auto graph = analyses.callGraph();
  struct Effects { bool reads = false, writes = false, no_recurse = true; };
  std::map<const Function*, Effects> effects;
  for (const auto& function : module.functions()) {
    auto& effect = effects[function.get()];
    if (function->isDeclaration()) { effect = {true, true, false}; continue; }
    effect.no_recurse = !graph->recursive(*function);
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions()) {
        if (instruction->opcode() == Opcode::Load) effect.reads = true;
        if (instruction->opcode() == Opcode::Store) effect.writes = true;
      }
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto& function : module.functions()) {
      auto& effect = effects.at(function.get()); const auto old = effect;
      for (const auto* callee : graph->node(*function).callees) {
        const auto& call = effects.at(callee);
        effect.reads |= call.reads; effect.writes |= call.writes; effect.no_recurse &= call.no_recurse;
      }
      if (effect.reads != old.reads || effect.writes != old.writes || effect.no_recurse != old.no_recurse) changed = true;
    }
  }
  std::size_t inferred = 0;
  for (const auto& function : module.functions()) {
    if (function->isDeclaration()) continue;
    const auto& effect = effects.at(function.get());
    const auto memory = effect.reads ? (effect.writes ? MemoryEffects::Unknown : MemoryEffects::ReadOnly)
                                     : (effect.writes ? MemoryEffects::WriteOnly : MemoryEffects::None);
    inferred += function->setInferredAttributes({memory, effect.no_recurse});
  }
  return inferred;
}
} // namespace nvc::middle
