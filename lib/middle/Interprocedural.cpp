#include "nvc/middle/Interprocedural.h"
#include "nvc/middle/ScalarOptimization.h"

namespace nvc::middle {
using namespace ir;
std::size_t inferFunctionAttributes(Module& module, ModuleAnalysisManager& analyses) {
  const auto graph = analyses.callGraph();
  struct Effects { bool reads = false, writes = false, no_recurse = true; };
  std::map<const Function*, Effects> effects;
  for (const auto& function : module.functions()) {
    auto& effect = effects[function.get()];
    if (function->isDeclaration() || function->linkage() == Linkage::External) {
      effect = {true, true, false}; continue;
    }
    effect.no_recurse = !graph->recursive(*function);
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions()) {
        if (instruction->opcode() == Opcode::Load) effect.reads = true;
        if (instruction->opcode() == Opcode::Store) effect.writes = true;
        if (instruction->isVolatile()) { effect.reads = true; effect.writes = true; }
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
std::size_t propagateInterproceduralConstants(Module& module, FunctionAnalysisManager& functions,
                                               ModuleAnalysisManager& modules) {
  std::size_t rewritten = 0;
  while (true) {
    const auto graph = modules.callGraph();
    std::vector<std::pair<Argument*, ConstantInt*>> arguments;
    for (const auto& function : module.functions()) {
      if (function->isDeclaration() || graph->node(*function).external_caller) continue;
      for (const auto& argument : function->arguments()) {
        if (!argument->type().isInteger() || argument->uses().empty()) continue;
        ConstantInt* candidate = nullptr; bool known = true;
        for (const auto* use : function->uses()) {
          auto& actual = use->user().operand(argument->index() + 1);
          if (&actual == argument.get()) continue; // An unchanged self-recursive argument.
          if (actual.kind() != ValueKind::ConstantInt) { known = false; break; }
          auto* constant = &static_cast<ConstantInt&>(actual);
          if (candidate && candidate != constant) { known = false; break; }
          candidate = constant;
        }
        if (known && candidate) arguments.push_back({argument.get(), candidate});
      }
    }
    std::size_t round = arguments.size();
    for (const auto& argument : arguments) argument.first->replaceAllUsesWith(*argument.second);
    for (const auto& function : module.functions()) round += propagateSparseConstants(*function, functions);
    std::vector<std::pair<Instruction*, ConstantInt*>> returns;
    for (const auto& function : module.functions()) {
      if (function->isDeclaration() || function->linkage() != Linkage::Internal || !function->returnType().isInteger()) continue;
      ConstantInt* candidate = nullptr; bool known = true;
      for (const auto& block : function->blocks())
        for (const auto& instruction : block->instructions()) {
          if (instruction->opcode() != Opcode::Ret) continue;
          if (instruction->operand(0).kind() != ValueKind::ConstantInt) { known = false; continue; }
          auto* value = &static_cast<ConstantInt&>(instruction->operand(0));
          if (candidate && candidate != value) known = false;
          candidate = value;
        }
      if (!known || !candidate) continue;
      for (const auto* use : function->uses()) {
        auto& call = use->user();
        if (call.opcode() == Opcode::Call && &call.operandUse(0) == use && !call.uses().empty())
          returns.push_back({&call, candidate});
      }
    }
    for (const auto& returned : returns) returned.first->replaceAllUsesWith(*returned.second);
    round += returns.size(); rewritten += round;
    if (round == 0) return rewritten;
  }
}
} // namespace nvc::middle
