#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/DeadCode.h"

#include <algorithm>

namespace nvc::middle {
using namespace ir;
std::size_t eliminateRedundantValues(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  const auto dominators = analyses.dominatorTree(function);
  using Table = std::map<std::vector<std::size_t>, Value*>;
  struct Task { const BasicBlock* block; Table available; };
  std::vector<Task> work{{function.blocks().front().get(), {}}};
  std::map<const Value*, std::size_t> value_numbers;
  std::map<const Type*, std::size_t> type_numbers;
  auto value_number = [&](const Value& value) {
    const auto inserted = value_numbers.emplace(&value, value_numbers.size()); return inserted.first->second;
  };
  auto type_number = [&](const Type* type) {
    const auto inserted = type_numbers.emplace(type, type_numbers.size()); return inserted.first->second;
  };
  std::size_t removed = 0;
  while (!work.empty()) {
    auto task = std::move(work.back()); work.pop_back();
    struct MemoryValue { Value* address; const Type* type; Value* value; };
    std::vector<MemoryValue> memory;
    std::vector<Instruction*> instructions;
    for (const auto& instruction : task.block->instructions()) instructions.push_back(instruction.get());
    for (auto* instruction : instructions) {
      const auto opcode = instruction->opcode();
      if (opcode == Opcode::Call || instruction->isVolatile()) { memory.clear(); continue; }
      if (opcode == Opcode::Store) {
        BasicAliasAnalysis aliases(function);
        auto& address = instruction->operand(1);
        memory.erase(std::remove_if(memory.begin(), memory.end(), [&](const auto& entry) {
          return aliases.alias(address, *entry.address) != AliasResult::NoAlias;
        }), memory.end());
        memory.push_back({&address, instruction->memoryType(), &instruction->operand(0)}); continue;
      }
      Value* replacement = nullptr;
      if (opcode == Opcode::Load) {
        BasicAliasAnalysis aliases(function);
        for (const auto& entry : memory)
          if (entry.type == instruction->memoryType() &&
              aliases.alias(*entry.address, instruction->operand(0)) == AliasResult::MustAlias) {
            replacement = entry.value; break;
          }
        if (!replacement) memory.push_back({&instruction->operand(0), instruction->memoryType(), instruction});
      } else if (opcode == Opcode::Add || opcode == Opcode::Sub || opcode == Opcode::Mul ||
                 opcode == Opcode::ICmp || opcode == Opcode::GEP) {
        std::vector<std::size_t> operands;
        for (std::size_t i = 0; i < instruction->operandCount(); ++i) operands.push_back(value_number(instruction->operand(i)));
        if (opcode == Opcode::Add || opcode == Opcode::Mul ||
            (opcode == Opcode::ICmp && (instruction->predicate() == Predicate::EQ || instruction->predicate() == Predicate::NE)))
          if (operands[1] < operands[0]) std::swap(operands[0], operands[1]);
        std::vector<std::size_t> key{static_cast<std::size_t>(opcode), type_number(&instruction->type()),
                                   type_number(instruction->memoryType()), static_cast<std::size_t>(instruction->predicate())};
        key.insert(key.end(), operands.begin(), operands.end());
        auto found = task.available.find(key);
        if (found != task.available.end()) replacement = found->second;
        else task.available.emplace(std::move(key), instruction);
      }
      if (replacement) {
        instruction->replaceAllUsesWith(*replacement); instruction->block().erase(*instruction); ++removed;
      }
    }
    const auto& children = dominators->children(*task.block);
    for (auto child = children.rbegin(); child != children.rend(); ++child) work.push_back({*child, task.available});
  }
  analyses.invalidate(function, true);
  return removed + eliminateDeadCode(function);
}
} // namespace nvc::middle
