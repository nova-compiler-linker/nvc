#include "nvc/middle/Mem2Reg.h"

#include <algorithm>
#include <stdexcept>

namespace nvc::middle {
namespace {
using namespace ir;

bool loadsSlot(const Instruction& instruction, const Instruction& slot) {
  return instruction.opcode() == Opcode::Load && &instruction.operand(0) == &slot;
}
bool storesSlot(const Instruction& instruction, const Instruction& slot) {
  return instruction.opcode() == Opcode::Store && &instruction.operand(1) == &slot;
}

bool promoteSlot(Instruction& slot, Function& function, const DominatorTree& tree,
                 Mem2RegResult& result) {
  const auto count = function.blocks().size();
  // Only blocks that actually reference this slot need an instruction scan;
  // the dataflow below still covers every block so definitions propagate.
  std::vector<char> has_use(count, 0);
  for (const auto* use : slot.uses()) {
    const auto& user = use->user();
    if (!tree.reachable(user.block()) || user.isVolatile()) return false;
    if (loadsSlot(user, slot)) {
      if (&user.type() != slot.memoryType()) return false;
    } else if (storesSlot(user, slot)) {
      if (&user.operand(0) == &slot || &user.operand(0).type() != slot.memoryType()) return false;
    } else {
      return false; // Address escapes or has an unsupported use.
    }
    has_use[tree.indexOf(user.block())] = 1;
  }

  std::vector<bool> writes(count, false), reads_before_write(count, false), reachable(count, false);
  for (std::size_t b = 0; b < count; ++b) {
    const auto& block = *function.blocks()[b];
    reachable[b] = tree.reachable(block);
    if (!reachable[b] || !has_use[b]) continue;
    for (const auto& instruction : block.instructions()) {
      if (loadsSlot(*instruction, slot) && !writes[b]) reads_before_write[b] = true;
      if (storesSlot(*instruction, slot)) writes[b] = true;
    }
  }

  // Must-definition dataflow. Loops start at top; the entry boundary is uninitialized.
  std::vector<bool> initialized_in(count, true), initialized_out(count, true);
  initialized_in[0] = false;
  initialized_out[0] = writes[0];
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t b = 0; b < count; ++b) {
      if (!reachable[b]) continue;
      bool in = b != 0;
      if (b != 0) {
        for (const auto* predecessor : tree.predecessors(*function.blocks()[b])) {
          const auto p = tree.indexOf(*predecessor);
          if (reachable[p]) in = in && initialized_out[p];
        }
      }
      const bool out = writes[b] || in;
      if (initialized_in[b] != in || initialized_out[b] != out) {
        initialized_in[b] = in;
        initialized_out[b] = out;
        changed = true;
      }
    }
  }
  for (std::size_t b = 0; b < count; ++b)
    if (reachable[b] && reads_before_write[b] && !initialized_in[b]) return false;

  // Pruned phi placement: don't manufacture values on paths where the slot isn't live.
  std::vector<bool> live_in = reads_before_write;
  changed = true;
  while (changed) {
    changed = false;
    for (std::size_t b = count; b-- > 0;) {
      if (!reachable[b] || writes[b] || live_in[b]) continue;
      for (const auto* successor : tree.successors(*function.blocks()[b])) {
        if (live_in[tree.indexOf(*successor)]) {
          live_in[b] = true;
          changed = true;
          break;
        }
      }
    }
  }

  std::vector<bool> needs_phi(count, false), queued(count, false);
  std::vector<std::size_t> work;
  for (std::size_t b = 0; b < count; ++b) {
    if (reachable[b] && writes[b]) {
      queued[b] = true;
      work.push_back(b);
    }
  }
  for (std::size_t cursor = 0; cursor < work.size(); ++cursor) {
    for (const auto* frontier : tree.frontier(*function.blocks()[work[cursor]])) {
      const auto b = tree.indexOf(*frontier);
      if (!live_in[b] || needs_phi[b]) continue;
      needs_phi[b] = true;
      if (!queued[b]) {
        queued[b] = true;
        work.push_back(b);
      }
    }
  }
  // A dead predecessor still needs a phi edge. Preserve the slot rather than invent undef.
  for (std::size_t b = 0; b < count; ++b) {
    if (!needs_phi[b]) continue;
    for (const auto* predecessor : tree.predecessors(*function.blocks()[b]))
      if (!tree.reachable(*predecessor)) return false;
  }

  std::vector<Instruction*> phis(count, nullptr);
  for (std::size_t b = 0; b < count; ++b) {
    if (needs_phi[b]) {
      phis[b] = &function.blocks()[b]->insertPhi(*slot.memoryType());
      ++result.inserted_phis;
    }
  }

  struct RenameTask { std::size_t block; Value* incoming; };
  std::vector<RenameTask> rename{{0, nullptr}};
  std::vector<Instruction*> erase;
  while (!rename.empty()) {
    const auto task = rename.back();
    rename.pop_back();
    const auto b = task.block;
    auto& block = *function.blocks()[b];
    Value* current = phis[b] ? phis[b] : task.incoming;
    if (has_use[b]) {
      for (const auto& instruction : block.instructions()) {
        if (loadsSlot(*instruction, slot)) {
          if (!current) throw std::logic_error("mem2reg lost a proven reaching definition");
          instruction->replaceAllUsesWith(*current);
          erase.push_back(instruction.get());
        } else if (storesSlot(*instruction, slot)) {
          current = &instruction->operand(0);
          erase.push_back(instruction.get());
        }
      }
    }
    for (const auto* successor : tree.successors(block)) {
      if (auto* phi = phis[tree.indexOf(*successor)]) {
        if (!current) throw std::logic_error("mem2reg phi edge has no reaching definition");
        phi->addIncoming(*current, block);
      }
    }
    const auto& children = tree.children(block);
    for (auto child = children.rbegin(); child != children.rend(); ++child)
      rename.push_back({tree.indexOf(**child), current});
  }
  for (auto* instruction : erase) instruction->block().erase(*instruction);
  slot.block().erase(slot);
  ++result.promoted_allocas;
  return true;
}
} // namespace

Mem2RegResult promoteMemoryToRegister(ir::Function& function, FunctionAnalysisManager& analyses) {
  Mem2RegResult result;
  if (function.isDeclaration()) return result;
  if (function.blocks().empty()) throw std::invalid_argument("mem2reg requires a function entry block");
  const auto tree = analyses.dominatorTree(function);
  std::vector<ir::Instruction*> slots;
  for (const auto& instruction : function.blocks().front()->instructions())
    if (instruction->opcode() == ir::Opcode::Alloca) slots.push_back(instruction.get());
  for (auto* slot : slots) promoteSlot(*slot, function, *tree, result);
  return result;
}

} // namespace nvc::middle
