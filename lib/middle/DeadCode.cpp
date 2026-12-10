#include "nvc/middle/DeadCode.h"

#include <set>

namespace nvc::middle {
using namespace ir;

bool hasObservableEffect(const Instruction& instruction) noexcept {
  return instruction.isTerminator() || instruction.isCall() ||
         instruction.opcode() == Opcode::Store ||
         (instruction.opcode() == Opcode::Load && instruction.isVolatile());
}

std::size_t eliminateDeadCode(Function& function) {
  std::set<Instruction*> alive;
  std::vector<Instruction*> work;
  for (const auto& block : function.blocks()) {
    for (const auto& instruction : block->instructions()) {
      alive.insert(instruction.get());
      if (instruction->uses().empty() && !hasObservableEffect(*instruction))
        work.push_back(instruction.get());
    }
  }
  std::size_t removed = 0;
  while (!work.empty()) {
    auto* instruction = work.back();
    work.pop_back();
    if (!alive.count(instruction) || !instruction->uses().empty() ||
        hasObservableEffect(*instruction)) continue;
    std::vector<Instruction*> operands;
    for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
      auto& value = instruction->operand(i);
      if (value.kind() == ValueKind::Instruction)
        operands.push_back(static_cast<Instruction*>(&value));
    }
    alive.erase(instruction);
    instruction->block().erase(*instruction);
    ++removed;
    work.insert(work.end(), operands.begin(), operands.end());
  }
  return removed;
}

std::size_t eliminateAggressiveDeadCode(Function& function) {
  std::set<const Instruction*> live;
  std::vector<const Instruction*> work;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions())
      if (hasObservableEffect(*instruction)) work.push_back(instruction.get());
  while (!work.empty()) {
    const auto* instruction = work.back();
    work.pop_back();
    if (!live.insert(instruction).second) continue;
    for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
      const auto& operand = instruction->operand(i);
      if (operand.kind() == ValueKind::Instruction)
        work.push_back(static_cast<const Instruction*>(&operand));
    }
  }
  std::vector<Instruction*> removed;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions())
      if (!live.count(instruction.get())) removed.push_back(instruction.get());
  function.eraseInstructions(removed);
  return removed.size();
}

namespace {
bool referencedByData(const Module& module, const Function* function) {
  for (const auto& data : module.dataConstants())
    for (const auto& relocation : data->relocations())
      if (relocation.target == function) return true;
  return false;
}
} // namespace

std::size_t eliminateGlobalDeadCode(Module& module) {
  std::set<const Function*> live;
  std::vector<const Function*> work;
  for (const auto& function : module.functions())
    if (function->linkage() == Linkage::External) work.push_back(function.get());
  for (const auto& data : module.dataConstants())
    for (const auto& relocation : data->relocations())
      if (relocation.target && relocation.target->kind() == ValueKind::Function)
        work.push_back(static_cast<const Function*>(relocation.target));
  while (!work.empty()) {
    const auto* function = work.back();
    work.pop_back();
    if (!live.insert(function).second) continue;
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions())
        for (std::size_t i = 0; i < instruction->operandCount(); ++i)
          if (instruction->operand(i).kind() == ValueKind::Function)
            work.push_back(static_cast<const Function*>(&instruction->operand(i)));
  }
  std::vector<Function*> removed;
  for (const auto& function : module.functions())
    if (!live.count(function.get())) removed.push_back(function.get());
  module.eraseFunctions(removed);
  std::vector<GlobalVariable*> globals;
  for (const auto& global : module.globals())
    if (global->linkage() == Linkage::Internal && global->uses().empty()) globals.push_back(global.get());
  module.eraseGlobals(globals);
  return removed.size();
}
std::size_t stripDeadPrototypes(Module& module) {
  std::vector<Function*> removed;
  for (const auto& function : module.functions())
    if (function->isDeclaration() && function->uses().empty() &&
        !referencedByData(module, function.get())) removed.push_back(function.get());
  module.eraseFunctions(removed);
  return removed.size();
}

} // namespace nvc::middle
