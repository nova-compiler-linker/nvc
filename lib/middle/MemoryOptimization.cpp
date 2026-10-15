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

} // namespace nvc::middle
