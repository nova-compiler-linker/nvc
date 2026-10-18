#include "nvc/middle/ScalarEvolution.h"

#include <limits>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;
namespace {
std::optional<std::uint64_t> tripCount(const AffineRecurrence& recurrence,
                                      const NaturalLoop& loop) {
  if (loop.blocks.size() != 2 || loop.exiting_blocks.size() != 1 ||
      loop.exiting_blocks[0] != loop.header || loop.latches.size() != 1 ||
      loop.latches[0]->instructions().back()->opcode() != Opcode::Br) return std::nullopt;
  if (recurrence.start->kind() != ValueKind::ConstantInt || recurrence.step_bits == 0) return std::nullopt;
  const auto& branch = *loop.header->instructions().back();
  if (branch.opcode() != Opcode::CondBr || branch.operand(0).kind() != ValueKind::Instruction ||
      branch.operand(1).kind() != ValueKind::BasicBlock ||
      !loop.contains(static_cast<const BasicBlock&>(branch.operand(1))) ||
      loop.contains(static_cast<const BasicBlock&>(branch.operand(2)))) return std::nullopt;
  const auto& compare = static_cast<const Instruction&>(branch.operand(0));
  if (compare.opcode() != Opcode::ICmp || &compare.operand(0) != recurrence.phi ||
      compare.operand(1).kind() != ValueKind::ConstantInt) return std::nullopt;
  const auto predicate = compare.predicate();
  const bool signed_compare = predicate == Predicate::SLT || predicate == Predicate::SLE;
  const bool inclusive = predicate == Predicate::ULE || predicate == Predicate::SLE;
  if (!signed_compare && predicate != Predicate::ULT && predicate != Predicate::ULE) return std::nullopt;
  const auto width = recurrence.phi->type().bits();
  const auto sign = std::uint64_t{1} << (width - 1);
  if (signed_compare && recurrence.step_bits >= sign) return std::nullopt;
  const auto maximum = width == 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << width) - 1;
  auto start = static_cast<const ConstantInt&>(*recurrence.start).bits();
  auto bound = static_cast<const ConstantInt&>(compare.operand(1)).bits();
  if (signed_compare) { start ^= sign; bound ^= sign; }
  if (start > bound || (start == bound && !inclusive)) return 0;
  const auto distance = bound - start;
  const auto step = recurrence.step_bits;
  const auto quotient = distance / step;
  if (inclusive && quotient == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
  const auto count = quotient + (inclusive || distance % step != 0);
  if (count > (maximum - start) / step) return std::nullopt;
  return count;
}
}
ScalarEvolution::ScalarEvolution(Function& function, const LoopInfo& loops)
    : function_(function), revision_(function.revision()) {
  for (const auto& loop : loops.loops()) {
    trip_counts_[loop.header] = std::nullopt;
    if (!loop.preheader || loop.latches.size() != 1 || loop.backedge_count != 1) continue;
    for (const auto& instruction : loop.header->instructions()) {
      if (instruction->opcode() != Opcode::Phi) break;
      if (!instruction->type().isInteger() || instruction->operandCount() != 4) continue;
      const Value* start = nullptr; const Value* update = nullptr;
      for (std::size_t i = 0; i < 4; i += 2) {
        if (&instruction->operand(i + 1) == loop.preheader) start = &instruction->operand(i);
        if (&instruction->operand(i + 1) == loop.latches[0]) update = &instruction->operand(i);
      }
      if (!start || !update || update->kind() != ValueKind::Instruction) continue;
      const auto& expression = static_cast<const Instruction&>(*update);
      const ConstantInt* step = nullptr;
      if (expression.opcode() != Opcode::Add && expression.opcode() != Opcode::Sub) continue;
      if (&expression.operand(0) == instruction.get() && expression.operand(1).kind() == ValueKind::ConstantInt)
        step = &static_cast<const ConstantInt&>(expression.operand(1));
      else if (expression.opcode() == Opcode::Add && &expression.operand(1) == instruction.get() &&
               expression.operand(0).kind() == ValueKind::ConstantInt)
        step = &static_cast<const ConstantInt&>(expression.operand(0));
      if (!step) continue;
      auto delta = step->bits();
      if (expression.opcode() == Opcode::Sub) delta = std::uint64_t{0} - delta;
      if (instruction->type().bits() < 64) delta &= (std::uint64_t{1} << instruction->type().bits()) - 1;
      const AffineRecurrence recurrence{instruction.get(), loop.header, start, delta};
      recurrences_[instruction.get()] = recurrence;
      const auto count = tripCount(recurrence, loop);
      if (count) trip_counts_[loop.header] = count;
    }
  }
}
void ScalarEvolution::requireFresh() const {
  if (!fresh()) throw std::logic_error("scalar evolution invalidated by IR mutation");
}
const AffineRecurrence* ScalarEvolution::recurrence(const Value& value) const {
  requireFresh(); const auto found = recurrences_.find(&value);
  return found == recurrences_.end() ? nullptr : &found->second;
}
std::optional<std::uint64_t> ScalarEvolution::constantTripCount(const BasicBlock& header) const {
  requireFresh();
  if (&header.function() != &function_) throw std::invalid_argument("trip count belongs to another function");
  const auto found = trip_counts_.find(&header);
  return found == trip_counts_.end() ? std::nullopt : found->second;
}

} // namespace nvc::middle
