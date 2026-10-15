#include "nvc/middle/MemoryOptimization.h"

#include <set>

namespace nvc::middle {
using namespace ir;

std::size_t eliminateDeadStores(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  const auto memory = analyses.memoryDependence(function);
  const auto aliases = analyses.basicAliasAnalysis(function);
  std::set<const Instruction*> dead;
  for (const auto& block : function.blocks()) {
    for (const auto& instruction : block->instructions()) {
      if (instruction->opcode() == Opcode::Store && !instruction->isVolatile()) {
        const auto dependency = memory->dependency(*instruction);
        if (dependency.kind == MemoryDependencyKind::Definition && dependency.instruction &&
            dependency.instruction->opcode() == Opcode::Store && !dependency.instruction->isVolatile())
          dead.insert(dependency.instruction);
      }
      if (instruction->opcode() != Opcode::Alloca || !aliases->isLocalNonEscaping(*instruction)) continue;
      bool unread = true;
      for (const auto* use : instruction->uses()) {
        if (use->user().opcode() == Opcode::Load || use->user().isVolatile()) unread = false;
      }
      if (unread)
        for (const auto* use : instruction->uses()) dead.insert(&use->user());
    }
  }
  // Delete in deterministic program order, after all snapshot queries have completed.
  std::vector<Instruction*> removed;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions())
      if (dead.count(instruction.get())) removed.push_back(instruction.get());
  function.eraseInstructions(removed);
  analyses.invalidate(function, true);
  return removed.size();
}

SROAResult scalarReplaceAggregates(Function& function) {
  SROAResult result;
  if (function.isDeclaration()) return result;
  using Path = std::vector<unsigned>;
  std::vector<Instruction*> slots;
  for (const auto& instruction : function.blocks().front()->instructions())
    if (instruction->opcode() == Opcode::Alloca && instruction->memoryType()->isAggregate())
      slots.push_back(instruction.get());
  for (auto* slot : slots) {
    struct Address { Instruction* value; Path path; const Type* type; };
    std::vector<Address> work{{slot, {}, slot->memoryType()}};
    std::map<Path, std::pair<const Type*, std::vector<Instruction*>>> leaves;
    std::set<Instruction*> seen{slot};
    std::vector<Instruction*> removed{slot};
    bool supported = true;
    for (std::size_t cursor = 0; supported && cursor < work.size(); ++cursor) {
      const auto address = work[cursor];
      if (address.type->isFirstClass()) {
        auto& leaf = leaves[address.path];
        leaf.first = address.type; leaf.second.push_back(address.value);
      }
      for (const auto* use : address.value->uses()) {
        auto& user = use->user();
        if (user.opcode() == Opcode::GEP && &user.operand(0) == address.value && user.indexedType()) {
          if (seen.insert(&user).second) {
            Path path = address.path;
            for (std::size_t i = 2; i < user.operandCount(); ++i)
              path.push_back(static_cast<unsigned>(static_cast<const ConstantInt&>(user.operand(i)).bits()));
            work.push_back({&user, std::move(path), user.indexedType()});
            removed.push_back(&user);
          }
        } else if (!user.isVolatile() && address.type->isFirstClass() &&
                   ((user.opcode() == Opcode::Load && &user.operand(0) == address.value) ||
                    (user.opcode() == Opcode::Store && &user.operand(1) == address.value &&
                     &user.operand(0) != address.value))) {
          // Scalar accesses are redirected only after the entire object is checked.
        } else {
          supported = false; break;
        }
      }
    }
    if (!supported) continue;
    for (const auto& leaf : leaves) {
      auto& scalar = function.blocks().front()->insertAlloca(*leaf.second.first);
      for (auto* address : leaf.second.second) address->replaceAllUsesWith(scalar);
      ++result.created_allocas;
    }
    function.eraseInstructions(removed);
    ++result.scalarized_allocas;
  }
  return result;
}

} // namespace nvc::middle
