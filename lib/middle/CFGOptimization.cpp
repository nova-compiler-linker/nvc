#include "nvc/middle/CFGOptimization.h"
#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/DeadCode.h"

#include <map>
#include <set>

namespace nvc::middle {
using namespace ir;
namespace {
void trimIncoming(BasicBlock& target, BasicBlock& predecessor, std::size_t remaining) {
  for (const auto& phi : target.instructions()) {
    if (phi->opcode() != Opcode::Phi) break;
    std::vector<std::pair<Value*, BasicBlock*>> incoming;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < phi->operandCount(); i += 2) {
      auto* block = &static_cast<BasicBlock&>(phi->operand(i + 1));
      if (block != &predecessor || kept++ < remaining) incoming.push_back({&phi->operand(i), block});
    }
    phi->setIncoming(incoming);
  }
}
}
std::size_t simplifyCFG(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  std::size_t changes = 0;
  while (true) {
    bool changed = false;
    for (const auto& block : function.blocks()) {
      auto& branch = *block->instructions().back();
      if (branch.opcode() != Opcode::CondBr) continue;
      auto& yes = static_cast<BasicBlock&>(branch.operand(1));
      auto& no = static_cast<BasicBlock&>(branch.operand(2));
      if (&yes != &no && branch.operand(0).kind() != ValueKind::ConstantInt) continue;
      auto& target = &yes == &no || static_cast<const ConstantInt&>(branch.operand(0)).bits() ? yes : no;
      trimIncoming(yes, *block, &target == &yes ? 1 : 0);
      if (&no != &yes) trimIncoming(no, *block, &target == &no ? 1 : 0);
      block->erase(branch); Builder(*block).branch(target); changed = true; ++changes;
    }
    const auto dominators = analyses.dominatorTree(function);
    std::vector<BasicBlock*> unreachable;
    std::set<const BasicBlock*> dead;
    for (const auto& block : function.blocks())
      if (!dominators->reachable(*block)) { unreachable.push_back(block.get()); dead.insert(block.get()); }
    if (!dead.empty()) {
      for (const auto& block : function.blocks()) {
        if (dead.count(block.get())) continue;
        for (const auto& phi : block->instructions()) {
          if (phi->opcode() != Opcode::Phi) break;
          std::vector<std::pair<Value*, BasicBlock*>> incoming;
          for (std::size_t i = 0; i < phi->operandCount(); i += 2) {
            auto* predecessor = &static_cast<BasicBlock&>(phi->operand(i + 1));
            if (!dead.count(predecessor)) incoming.push_back({&phi->operand(i), predecessor});
          }
          phi->setIncoming(incoming);
        }
      }
      function.eraseBlocks(unreachable); changes += unreachable.size(); changed = true;
    }
    for (const auto& block : function.blocks()) {
      std::vector<Instruction*> phis;
      for (const auto& instruction : block->instructions()) {
        if (instruction->opcode() != Opcode::Phi) break;
        phis.push_back(instruction.get());
      }
      for (auto* phi : phis) {
        bool ignored = false;
        if (auto* value = simplifyInstruction(*phi, ignored)) {
          phi->replaceAllUsesWith(*value); block->erase(*phi); changed = true; ++changes;
        }
      }
    }
    const auto cfg = analyses.dominatorTree(function);
    bool merged = false;
    // Collect all merge candidates from one CFG snapshot, then merge them in a
    // single pass.  Rebuilding the dominator tree after every individual merge
    // makes a long chain of mergeable blocks O(B^4); revalidate locally instead.
    std::vector<std::pair<BasicBlock*, BasicBlock*>> candidates;
    for (const auto& block : function.blocks()) {
      if (block.get() == function.blocks().front().get() || cfg->predecessors(*block).size() != 1) continue;
      auto& predecessor = *const_cast<BasicBlock*>(cfg->predecessors(*block)[0]);
      if (&predecessor == block.get()) continue;
      const auto& terminator = *predecessor.instructions().back();
      if (terminator.opcode() != Opcode::Br || &terminator.operand(0) != block.get()) continue;
      candidates.push_back({block.get(), &predecessor});
    }
    std::set<BasicBlock*> erased;
    for (const auto& candidate : candidates) {
      auto& block = *candidate.first;
      auto& predecessor = *candidate.second;
      if (erased.count(&block) || erased.count(&predecessor)) continue;
      // A previous merge may have replaced the predecessor's terminator or
      // erased it; only the candidate's own local facts are trusted here.
      if (predecessor.instructions().empty()) continue;
      auto& terminator = *predecessor.instructions().back();
      if (terminator.opcode() != Opcode::Br || &terminator.operand(0) != &block) continue;
      std::map<Value*, Value*> values;
      auto mapped = [&](Value& value) -> Value& {
        const auto found = values.find(&value); return found == values.end() ? value : *found->second;
      };
      predecessor.erase(terminator); Builder builder(predecessor);
      for (const auto& instruction : block.instructions()) {
        if (instruction->opcode() == Opcode::Phi) { values[instruction.get()] = &mapped(instruction->operand(0)); continue; }
        std::vector<Value*> operands;
        for (std::size_t i = 0; i < instruction->operandCount(); ++i) operands.push_back(&mapped(instruction->operand(i)));
        if (!instruction->isTerminator()) values[instruction.get()] = &builder.clone(*instruction, operands);
        else {
          switch (instruction->opcode()) {
          case Opcode::Br: builder.branch(static_cast<BasicBlock&>(*operands[0])); break;
          case Opcode::CondBr:
            builder.conditionalBranch(*operands[0], static_cast<BasicBlock&>(*operands[1]), static_cast<BasicBlock&>(*operands[2])); break;
          case Opcode::Ret: if (operands.empty()) builder.retVoid(); else builder.ret(*operands[0]); break;
          case Opcode::Unreachable: builder.unreachable(); break;
          default: break;
          }
        }
      }
      for (const auto& instruction : block.instructions()) {
        const auto found = values.find(instruction.get());
        if (found != values.end()) instruction->replaceAllUsesWith(*found->second);
      }
      for (const auto& target : function.blocks()) {
        if (target.get() == &block) continue;
        for (const auto& phi : target->instructions()) {
          if (phi->opcode() != Opcode::Phi) break;
          for (std::size_t i = 1; i < phi->operandCount(); i += 2)
            if (&phi->operand(i) == &block) phi->setOperand(i, predecessor);
        }
      }
      erased.insert(&block);
      function.eraseBlocks({&block});
      merged = true;
      ++changes;
    }
    analyses.invalidate(function, !(changed || merged));
    if (!changed && !merged) break;
  }
  return changes + eliminateDeadCode(function);
}
} // namespace nvc::middle
