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
        if (instruction->opcode() == Opcode::IndirectCall) effect = {true, true, false};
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
std::size_t inlineSmallFunctions(Module& module, ModuleAnalysisManager& analyses) {
  std::size_t inlined = 0;
  while (true) {
    const auto graph = analyses.callGraph();
    Instruction* selected = nullptr; Function* callee = nullptr;
    for (const auto& caller : module.functions()) {
      std::size_t size = 0;
      for (const auto& block : caller->blocks()) size += block->instructions().size();
      for (const auto& block : caller->blocks()) {
        for (const auto& instruction : block->instructions()) {
          if (instruction->opcode() != Opcode::Call) continue;
          auto& candidate = static_cast<Function&>(instruction->operand(0));
          if (&candidate == caller.get() || candidate.isDeclaration() || candidate.linkage() != Linkage::Internal ||
              candidate.blocks().size() != 1 || graph->recursive(candidate)) continue;
          const auto& body = candidate.blocks()[0]->instructions();
          if (body.size() > 32 || size + body.size() > 256 || body.back()->opcode() != Opcode::Ret) continue;
          bool supported = true;
          for (const auto& operation : body)
            if (operation->opcode() == Opcode::Alloca || operation->opcode() == Opcode::Phi) supported = false;
          if (supported) { selected = instruction.get(); callee = &candidate; break; }
        }
        if (selected) break;
      }
      if (selected) break;
    }
    if (!selected) return inlined;
    std::map<Value*, Value*> values;
    for (std::size_t i = 0; i < callee->arguments().size(); ++i) values[&callee->argument(i)] = &selected->operand(i + 1);
    auto mapped = [&](Value& value) -> Value& {
      const auto found = values.find(&value); return found == values.end() ? value : *found->second;
    };
    for (const auto& instruction : callee->blocks()[0]->instructions()) {
      if (instruction->opcode() == Opcode::Ret) {
        if (instruction->operandCount()) selected->replaceAllUsesWith(mapped(instruction->operand(0)));
        break;
      }
      std::vector<Value*> operands;
      for (std::size_t i = 0; i < instruction->operandCount(); ++i) operands.push_back(&mapped(instruction->operand(i)));
      values[instruction.get()] = &selected->block().cloneBefore(*selected, *instruction, operands);
    }
    selected->block().erase(*selected); ++inlined;
  }
}
std::size_t eliminateTailRecursion(Function& function) {
  if (function.isDeclaration() || function.linkage() != Linkage::Internal) return 0;
  std::vector<Instruction*> tails;
  for (const auto& block : function.blocks()) {
    for (const auto& instruction : block->instructions())
      if (instruction->opcode() == Opcode::Alloca) return 0;
    const auto& body = block->instructions();
    if (body.size() < 2 || body.back()->opcode() != Opcode::Ret) continue;
    auto& call = *body[body.size() - 2];
    if (call.opcode() != Opcode::Call || &call.operand(0) != &function) continue;
    const auto& ret = *body.back();
    if (function.returnType().isVoid() ? !call.uses().empty()
        : (ret.operandCount() != 1 || &ret.operand(0) != &call || call.uses().size() != 1)) continue;
    tails.push_back(&call);
  }
  if (tails.empty()) return 0;
  auto& header = *function.blocks().front();
  auto& entry = function.addEntryBlock(); Builder(entry).branch(header);
  std::vector<Instruction*> phis;
  for (const auto& argument : function.arguments()) phis.push_back(&header.insertPhi(argument->type()));
  for (std::size_t i = 0; i < phis.size(); ++i) function.argument(i).replaceAllUsesWith(*phis[i]);
  for (std::size_t i = 0; i < phis.size(); ++i) phis[i]->addIncoming(function.argument(i), entry);
  for (auto* call : tails) {
    auto& block = call->block();
    for (std::size_t i = 0; i < phis.size(); ++i) phis[i]->addIncoming(call->operand(i + 1), block);
    block.erase(*block.instructions().back()); block.erase(*call); Builder(block).branch(header);
  }
  return tails.size();
}
std::size_t eliminateDeadArguments(Module& module, ModuleAnalysisManager& analyses) {
  std::size_t removed = 0;
  while (true) {
    const auto graph = analyses.callGraph();
    std::vector<std::pair<Function*, std::vector<std::size_t>>> plans;
    for (const auto& function : module.functions()) {
      if (function->isDeclaration() || graph->node(*function).external_caller) continue;
      std::vector<std::size_t> indices;
      for (const auto& argument : function->arguments())
        if (argument->uses().empty()) indices.push_back(argument->index());
      if (!indices.empty()) plans.push_back({function.get(), std::move(indices)});
    }
    if (plans.empty()) return removed;
    for (const auto& plan : plans) { plan.first->eraseUnusedArguments(plan.second); removed += plan.second.size(); }
  }
}
} // namespace nvc::middle
