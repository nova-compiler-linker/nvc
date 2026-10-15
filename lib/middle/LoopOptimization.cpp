#include "nvc/middle/LoopOptimization.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;

BasicBlock& splitPredecessors(Function& function, BasicBlock& target,
                              const std::vector<const BasicBlock*>& predecessors) {
  const std::set<const BasicBlock*> selected(predecessors.begin(), predecessors.end());
  if (&target.function() != &function || selected.empty()) throw std::invalid_argument("invalid edge split");
  for (const auto* predecessor : selected) {
    if (!predecessor || &predecessor->function() != &function || !predecessor->terminated())
      throw std::invalid_argument("invalid split predecessor");
    bool found = false;
    const auto& terminator = *predecessor->instructions().back();
    for (std::size_t i = 0; i < terminator.operandCount(); ++i)
      if (&terminator.operand(i) == &target) found = true;
    if (!found) throw std::invalid_argument("split predecessor has no target edge");
  }
  auto& bridge = function.addBlock();
  for (const auto& instruction : target.instructions()) {
    if (instruction->opcode() != Opcode::Phi) break;
    std::vector<std::pair<Value*, BasicBlock*>> kept, moved;
    for (std::size_t i = 0; i < instruction->operandCount(); i += 2) {
      auto* predecessor = &static_cast<BasicBlock&>(instruction->operand(i + 1));
      (selected.count(predecessor) ? moved : kept).push_back({&instruction->operand(i), predecessor});
    }
    if (moved.empty()) throw std::logic_error("verified phi is missing a split edge");
    Value* incoming = moved.front().first;
    if (!std::all_of(moved.begin(), moved.end(), [&](const auto& edge) { return edge.first == incoming; })) {
      auto& phi = bridge.insertPhi(instruction->type()); phi.setIncoming(moved); incoming = &phi;
    }
    kept.push_back({incoming, &bridge}); instruction->setIncoming(kept);
  }
  for (const auto* predecessor : predecessors) {
    auto& terminator = *predecessor->instructions().back();
    for (std::size_t i = 0; i < terminator.operandCount(); ++i)
      if (&terminator.operand(i) == &target) terminator.setOperand(i, bridge);
  }
  Builder(bridge).branch(target);
  return bridge;
}

std::size_t simplifyLoops(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  std::size_t splits = 0;
  while (true) {
    const auto info = analyses.loopInfo(function);
    const auto dominators = analyses.dominatorTree(function);
    std::vector<NaturalLoop> loops = info->loops();
    std::stable_sort(loops.begin(), loops.end(), [](const auto& a, const auto& b) { return a.depth > b.depth; });
    bool changed = false;
    for (const auto& loop : loops) {
      auto* header = const_cast<BasicBlock*>(loop.header);
      std::vector<const BasicBlock*> outside, inside;
      for (const auto* predecessor : dominators->predecessors(*header))
        (loop.contains(*predecessor) ? inside : outside).push_back(predecessor);
      if (!loop.preheader && !outside.empty()) {
        splitPredecessors(function, *header, outside); changed = true;
      } else if (loop.backedge_count > 1) {
        splitPredecessors(function, *header, inside); changed = true;
      } else if (!loop.dedicated_exits) {
        for (const auto* exit : loop.exit_blocks) {
          std::vector<const BasicBlock*> from_loop;
          bool shared = false;
          for (const auto* predecessor : dominators->predecessors(*exit)) {
            if (loop.contains(*predecessor)) from_loop.push_back(predecessor); else shared = true;
          }
          if (shared && !from_loop.empty()) {
            splitPredecessors(function, *const_cast<BasicBlock*>(exit), from_loop); changed = true; break;
          }
        }
      }
      if (changed) break;
    }
    if (!changed) break;
    ++splits; analyses.invalidate(function, false);
  }
  return splits;
}

} // namespace nvc::middle
