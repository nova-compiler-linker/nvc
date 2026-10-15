#include "nvc/middle/LoopOptimization.h"
#include "nvc/middle/ScalarEvolution.h"
#include "nvc/middle/DeadCode.h"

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

std::size_t rotateLoops(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  std::size_t rotated = 0;
  while (true) {
    const auto info = analyses.loopInfo(function);
    const auto dominators = analyses.dominatorTree(function);
    bool changed = false;
    for (const auto& loop : info->loops()) {
      if (!loop.simplified() || loop.blocks.size() != 2 || loop.exit_blocks.size() != 1) continue;
      auto& header = *const_cast<BasicBlock*>(loop.header);
      auto& body = *const_cast<BasicBlock*>(loop.latches[0]);
      auto& exit = *const_cast<BasicBlock*>(loop.exit_blocks[0]);
      auto& test = *header.instructions().back();
      auto& backedge = *body.instructions().back();
      if (dominators->predecessors(body).size() != 1 || dominators->predecessors(body)[0] != &header) continue;
      if (test.opcode() != Opcode::CondBr || backedge.opcode() != Opcode::Br ||
          &backedge.operand(0) != &header ||
          (!body.instructions().empty() && body.instructions()[0]->opcode() == Opcode::Phi)) continue;
      const bool body_on_true = &test.operand(1) == &body;
      if (&test.operand(body_on_true ? 2 : 1) != &exit) continue;
      std::vector<Instruction*> phis;
      for (const auto& instruction : header.instructions()) {
        if (instruction->opcode() != Opcode::Phi) break;
        phis.push_back(instruction.get());
      }
      if (header.instructions().size() != phis.size() + 2) continue;
      auto& compare = *header.instructions()[phis.size()];
      if (compare.opcode() != Opcode::ICmp || &test.operand(0) != &compare) continue;
      bool supported = true;
      for (const auto* use : compare.uses())
        if (&use->user().block() == &body) supported = false;
      struct State { Instruction* phi; Value* initial; Value* update; };
      std::vector<State> states;
      for (auto* phi : phis) {
        State state{phi, nullptr, nullptr};
        if (phi->operandCount() != 4) supported = false;
        for (std::size_t i = 0; i < phi->operandCount(); i += 2) {
          if (&phi->operand(i + 1) == &body) state.update = &phi->operand(i);
          if (&phi->operand(i + 1) == loop.preheader) state.initial = &phi->operand(i);
        }
        if (!state.initial || !state.update) supported = false;
        states.push_back(state);
      }
      if (!supported) continue;
      std::vector<Instruction*> original_body;
      for (const auto& instruction : body.instructions()) original_body.push_back(instruction.get());
      std::map<Value*, Value*> current, next;
      for (const auto& state : states) current[state.phi] = &body.insertPhi(state.phi->type());
      auto mapped = [&](Value& value) -> Value& {
        const auto found = current.find(&value); return found == current.end() ? value : *found->second;
      };
      for (const auto& state : states) {
        auto& phi = *static_cast<Instruction*>(current.at(state.phi));
        phi.addIncoming(*state.phi, header); phi.addIncoming(mapped(*state.update), body);
        next[state.phi] = &mapped(*state.update);
        state.phi->setIncoming({{state.initial, const_cast<BasicBlock*>(loop.preheader)}});
      }
      for (auto* instruction : original_body)
        for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
          auto& replacement = mapped(instruction->operand(i));
          if (&replacement != &instruction->operand(i)) instruction->setOperand(i, replacement);
        }
      auto next_value = [&](Value& value) -> Value& {
        const auto found = next.find(&value); return found == next.end() ? value : *found->second;
      };
      body.erase(backedge);
      Builder builder(body);
      auto& condition = builder.compare(compare.predicate(), next_value(compare.operand(0)),
                                        next_value(compare.operand(1)));
      next[&compare] = &condition;
      builder.conditionalBranch(condition, body_on_true ? body : exit, body_on_true ? exit : body);
      // Existing exit phis gain the newly added edge, evaluated after the body.
      std::vector<Instruction*> exit_phis;
      for (const auto& instruction : exit.instructions()) {
        if (instruction->opcode() != Opcode::Phi) break;
        exit_phis.push_back(instruction.get());
      }
      for (auto* phi : exit_phis) {
        Value* incoming = nullptr;
        for (std::size_t i = 0; i < phi->operandCount(); i += 2)
          if (&phi->operand(i + 1) == &header) incoming = &phi->operand(i);
        if (!incoming) throw std::logic_error("loop exit phi missing header edge");
        phi->addIncoming(next_value(*incoming), body);
      }
      std::vector<Value*> definitions(phis.begin(), phis.end()); definitions.push_back(&compare);
      for (auto* definition : definitions) {
        std::vector<std::pair<Instruction*, std::size_t>> uses;
        for (const auto& block : function.blocks()) {
          if (block.get() == &header || block.get() == &body) continue;
          for (const auto& instruction : block->instructions())
            for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
              if (&instruction->operand(i) != definition) continue;
              if (block.get() == &exit && instruction->opcode() == Opcode::Phi && i % 2 == 0 &&
                  &instruction->operand(i + 1) == &header) continue;
              uses.push_back({instruction.get(), i});
            }
        }
        if (uses.empty()) continue;
        auto& merged = exit.insertPhi(definition->type());
        merged.addIncoming(*definition, header); merged.addIncoming(next_value(*definition), body);
        for (const auto& use : uses) use.first->setOperand(use.second, merged);
      }
      ++rotated; analyses.invalidate(function, false); changed = true; break;
    }
    if (!changed) return rotated;
  }
}

std::size_t hoistLoopInvariants(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  const auto info = analyses.loopInfo(function);
  const auto dominators = analyses.dominatorTree(function);
  std::vector<NaturalLoop> loops = info->loops();
  std::stable_sort(loops.begin(), loops.end(), [](const auto& a, const auto& b) { return a.depth > b.depth; });
  std::size_t hoisted = 0;
  for (const auto& loop : loops) {
    if (!loop.preheader) continue;
    auto& preheader = *const_cast<BasicBlock*>(loop.preheader);
    bool changed = true;
    while (changed) {
      changed = false;
      std::vector<Instruction*> candidates;
      for (const auto* block : loop.blocks)
        for (const auto& instruction : block->instructions()) {
          const auto opcode = instruction->opcode();
          if (opcode != Opcode::Add && opcode != Opcode::Sub && opcode != Opcode::Mul &&
              opcode != Opcode::ICmp && opcode != Opcode::GEP) continue;
          bool invariant = true;
          for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
            const auto& operand = instruction->operand(i);
            if (operand.kind() != ValueKind::Instruction) continue;
            const auto& definition = static_cast<const Instruction&>(operand);
            if (loop.contains(definition.block()) || !dominators->dominates(definition.block(), preheader))
              invariant = false;
          }
          if (invariant) candidates.push_back(instruction.get());
        }
      for (auto* instruction : candidates) {
        std::vector<Value*> operands;
        for (std::size_t i = 0; i < instruction->operandCount(); ++i) operands.push_back(&instruction->operand(i));
        auto& replacement = preheader.cloneBeforeTerminator(*instruction, operands);
        instruction->replaceAllUsesWith(replacement);
        instruction->block().erase(*instruction); ++hoisted; changed = true;
      }
    }
  }
  analyses.invalidate(function, true);
  return hoisted;
}

std::size_t simplifyInductionVariables(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  const auto scalar = analyses.scalarEvolution(function);
  const auto loops = analyses.loopInfo(function);
  std::vector<std::pair<Instruction*, Instruction*>> duplicates;
  for (const auto& loop : loops->loops()) {
    std::vector<const AffineRecurrence*> representatives;
    for (const auto& instruction : loop.header->instructions()) {
      if (instruction->opcode() != Opcode::Phi) break;
      const auto* recurrence = scalar->recurrence(*instruction);
      if (!recurrence) continue;
      Instruction* representative = nullptr;
      for (const auto* previous : representatives)
        if (previous->start == recurrence->start && previous->step_bits == recurrence->step_bits &&
            &previous->phi->type() == &recurrence->phi->type())
          representative = const_cast<Instruction*>(previous->phi);
      if (representative) duplicates.push_back({instruction.get(), representative});
      else representatives.push_back(recurrence);
    }
  }
  std::vector<Instruction*> removed;
  for (const auto& pair : duplicates) { pair.first->replaceAllUsesWith(*pair.second); removed.push_back(pair.first); }
  function.eraseInstructions(removed);
  const auto dead_updates = removed.empty() ? 0 : eliminateDeadCode(function);
  analyses.invalidate(function, true);
  return duplicates.size() + dead_updates;
}

std::size_t unrollSmallLoops(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  std::size_t unrolled = 0;
  while (true) {
    const auto loops = analyses.loopInfo(function);
    const auto scalar = analyses.scalarEvolution(function);
    const auto dominators = analyses.dominatorTree(function);
    bool changed = false;
    for (const auto& loop : loops->loops()) {
      const auto count = scalar->constantTripCount(*loop.header);
      if (!loop.simplified() || loop.blocks.size() != 2 || loop.exit_blocks.size() != 1 || !count || *count > 16) continue;
      auto& header = *const_cast<BasicBlock*>(loop.header);
      auto& body = *const_cast<BasicBlock*>(loop.latches[0]);
      auto& exit = *const_cast<BasicBlock*>(loop.exit_blocks[0]);
      auto& preheader = *const_cast<BasicBlock*>(loop.preheader);
      auto& branch = *header.instructions().back();
      if (dominators->predecessors(body).size() != 1 || dominators->predecessors(body)[0] != &header) continue;
      if (branch.opcode() != Opcode::CondBr || &branch.operand(1) != &body || &branch.operand(2) != &exit ||
          body.instructions()[0]->opcode() == Opcode::Phi || body.instructions().size() * *count > 256) continue;
      std::vector<Instruction*> phis;
      for (const auto& instruction : header.instructions()) {
        if (instruction->opcode() != Opcode::Phi) break;
        phis.push_back(instruction.get());
      }
      if (header.instructions().size() != phis.size() + 2) continue;
      auto& compare = *header.instructions()[phis.size()];
      if (compare.opcode() != Opcode::ICmp || &branch.operand(0) != &compare) continue;
      std::map<Value*, Value*> values;
      std::vector<std::pair<Instruction*, Value*>> updates;
      bool supported = true;
      for (auto* phi : phis) {
        Value* initial = nullptr; Value* update = nullptr;
        if (phi->operandCount() != 4) supported = false;
        for (std::size_t i = 0; i < phi->operandCount(); i += 2) {
          if (&phi->operand(i + 1) == &preheader) initial = &phi->operand(i);
          if (&phi->operand(i + 1) == &body) update = &phi->operand(i);
        }
        if (!initial || !update) supported = false;
        values[phi] = initial; updates.push_back({phi, update});
      }
      if (*count == 0) {
        for (const auto& instruction : body.instructions())
          for (const auto* use : instruction->uses())
            if (&use->user().block() != &header && &use->user().block() != &body) supported = false;
      }
      if (!supported) continue;
      std::vector<BasicBlock*> copies;
      for (std::uint64_t i = 0; i < std::max(std::uint64_t{1}, *count); ++i) copies.push_back(&function.addBlock());
      auto mapped = [&](Value& value) -> Value& {
        const auto found = values.find(&value); return found == values.end() ? value : *found->second;
      };
      auto& context = function.type().context();
      for (std::uint64_t iteration = 0; iteration < *count; ++iteration) {
        Builder builder(*copies[static_cast<std::size_t>(iteration)]);
        values[&compare] = &context.integer(context.intType(1), 1);
        for (const auto& instruction : body.instructions()) {
          if (instruction->isTerminator()) continue;
          std::vector<Value*> operands;
          for (std::size_t i = 0; i < instruction->operandCount(); ++i) operands.push_back(&mapped(instruction->operand(i)));
          values[instruction.get()] = &builder.clone(*instruction, operands);
        }
        // Phi updates are simultaneous; capture all next values before overwriting any.
        std::vector<Value*> next;
        for (const auto& update : updates) next.push_back(&mapped(*update.second));
        for (std::size_t i = 0; i < updates.size(); ++i) values[updates[i].first] = next[i];
      }
      values[&compare] = &context.integer(context.intType(1), 0);
      for (std::size_t i = 0; i < copies.size(); ++i)
        Builder(*copies[i]).branch(i + 1 == copies.size() ? exit : *copies[i + 1]);
      auto& incoming_branch = *preheader.instructions().back();
      incoming_branch.setOperand(0, *copies.front());
      for (const auto& block : function.blocks()) {
        if (block.get() == &header || block.get() == &body) continue;
        for (const auto& instruction : block->instructions()) {
          if (block.get() == &exit && instruction->opcode() == Opcode::Phi) {
            std::vector<std::pair<Value*, BasicBlock*>> incoming;
            for (std::size_t i = 0; i < instruction->operandCount(); i += 2) {
              auto* predecessor = &static_cast<BasicBlock&>(instruction->operand(i + 1));
              incoming.push_back({&mapped(instruction->operand(i)), predecessor == &header ? copies.back() : predecessor});
            }
            instruction->setIncoming(incoming);
          } else {
            for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
              auto& replacement = mapped(instruction->operand(i));
              if (&replacement != &instruction->operand(i)) instruction->setOperand(i, replacement);
            }
          }
        }
      }
      function.eraseBlocks({&header, &body});
      ++unrolled; analyses.invalidate(function, false); changed = true; break;
    }
    if (!changed) return unrolled;
  }
}

} // namespace nvc::middle
