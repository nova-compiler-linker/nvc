#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/CFGOptimization.h"

#include <set>

namespace nvc::middle {
using namespace ir;
namespace {
enum class State { Unknown, Constant, Overdefined };
struct Lattice { State state = State::Unknown; std::uint64_t bits = 0; };
Lattice meet(Lattice a, Lattice b) {
  if (a.state == State::Unknown) return b;
  if (b.state == State::Unknown) return a;
  if (a.state == State::Overdefined || b.state == State::Overdefined || a.bits != b.bits)
    return {State::Overdefined, 0};
  return a;
}
}
std::size_t propagateSparseConstants(Function& function, FunctionAnalysisManager& analyses) {
  if (function.isDeclaration()) return 0;
  const auto cfg = analyses.dominatorTree(function);
  const auto count = function.blocks().size();
  std::vector<bool> executable(count, false); executable[0] = true;
  std::set<std::pair<std::size_t, std::size_t>> edges;
  std::map<const Value*, Lattice> values;
  auto value = [&](const Value& input) -> Lattice {
    if (input.kind() == ValueKind::ConstantInt) return {State::Constant, static_cast<const ConstantInt&>(input).bits()};
    if (input.kind() != ValueKind::Instruction) return {State::Overdefined, 0};
    return values[&input];
  };
  bool changed = true;
  while (changed) {
    changed = false;
    auto mark_edge = [&](std::size_t b, const Value& target) {
      const auto next = cfg->indexOf(static_cast<const BasicBlock&>(target));
      if (edges.insert({b, next}).second) changed = true;
      if (!executable[next]) { executable[next] = true; changed = true; }
    };
    for (std::size_t b = 0; b < count; ++b) {
      if (!executable[b]) continue;
      for (const auto& instruction : function.blocks()[b]->instructions()) {
        const auto opcode = instruction->opcode();
        if (opcode == Opcode::Br) { mark_edge(b, instruction->operand(0)); continue; }
        if (opcode == Opcode::CondBr) {
          const auto condition = value(instruction->operand(0));
          if (condition.state == State::Constant) mark_edge(b, instruction->operand(condition.bits ? 1 : 2));
          else if (condition.state == State::Overdefined) {
            mark_edge(b, instruction->operand(1)); mark_edge(b, instruction->operand(2));
          }
          continue;
        }
        if (instruction->type().isVoid()) continue;
        Lattice result{State::Overdefined, 0};
        if (opcode == Opcode::Phi) {
          result = {};
          for (std::size_t i = 0; i < instruction->operandCount(); i += 2) {
            const auto p = cfg->indexOf(static_cast<const BasicBlock&>(instruction->operand(i + 1)));
            if (edges.count({p, b})) result = meet(result, value(instruction->operand(i)));
          }
        } else if (opcode == Opcode::Add || opcode == Opcode::Sub || opcode == Opcode::Mul || opcode == Opcode::ICmp) {
          const auto left = value(instruction->operand(0)), right = value(instruction->operand(1));
          if (opcode == Opcode::Mul && ((left.state == State::Constant && left.bits == 0) ||
                                        (right.state == State::Constant && right.bits == 0))) result = {State::Constant, 0};
          else if ((opcode == Opcode::Sub || opcode == Opcode::ICmp) &&
                   &instruction->operand(0) == &instruction->operand(1))
            result = {State::Constant, opcode == Opcode::Sub ? 0u :
                          static_cast<unsigned>(evaluateIntegerComparison(instruction->predicate(), 0, 0, 1))};
          else if (left.state == State::Overdefined || right.state == State::Overdefined) result = {State::Overdefined, 0};
          else if (left.state == State::Unknown || right.state == State::Unknown) result = {};
          else {
            std::uint64_t bits = 0;
            if (opcode == Opcode::Add) bits = left.bits + right.bits;
            if (opcode == Opcode::Sub) bits = left.bits - right.bits;
            if (opcode == Opcode::Mul) bits = left.bits * right.bits;
            if (opcode == Opcode::ICmp) bits = evaluateIntegerComparison(instruction->predicate(), left.bits, right.bits,
                                                                        instruction->operand(0).type().bits());
            if (instruction->type().bits() < 64) bits &= (std::uint64_t{1} << instruction->type().bits()) - 1;
            result = {State::Constant, bits};
          }
        }
        const auto joined = meet(values[instruction.get()], result);
        auto& old = values[instruction.get()];
        if (old.state != joined.state || old.bits != joined.bits) { old = joined; changed = true; }
      }
    }
  }
  std::vector<Instruction*> constants;
  for (std::size_t b = 0; b < count; ++b)
    if (executable[b])
      for (const auto& instruction : function.blocks()[b]->instructions())
        if (instruction->type().isInteger() && values[instruction.get()].state == State::Constant)
          constants.push_back(instruction.get());
  for (auto* instruction : constants) {
    auto& constant = function.type().context().integer(instruction->type(), values.at(instruction).bits);
    instruction->replaceAllUsesWith(constant); instruction->block().erase(*instruction);
  }
  analyses.invalidate(function, true);
  return constants.size() + simplifyCFG(function, analyses);
}
} // namespace nvc::middle
