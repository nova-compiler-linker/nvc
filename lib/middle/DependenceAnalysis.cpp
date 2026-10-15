#include "nvc/middle/DependenceAnalysis.h"

#include <stdexcept>

namespace nvc::middle {
using namespace ir;
Dependence DependenceAnalysis::between(const Instruction& source, const Instruction& destination) const {
  if (!fresh()) throw std::logic_error("dependence analysis invalidated by IR mutation");
  if (&source.block().function() != &function_ || &destination.block().function() != &function_)
    throw std::invalid_argument("dependence query belongs to another function");
  bool carried = false;
  for (const auto& loop : loops_->loops())
    if (loop.contains(source.block()) && loop.contains(destination.block())) carried = true;
  const bool source_load = source.opcode() == Opcode::Load, dest_load = destination.opcode() == Opcode::Load;
  const bool source_store = source.opcode() == Opcode::Store, dest_store = destination.opcode() == Opcode::Store;
  if (source.opcode() == Opcode::Call || destination.opcode() == Opcode::Call ||
      source.isVolatile() || destination.isVolatile()) return {DependenceKind::Unknown, carried};
  if ((!source_load && !source_store) || (!dest_load && !dest_store) || (source_load && dest_load))
    return {DependenceKind::Independent, false};
  const auto relation = aliases_->alias(source.operand(source_load ? 0 : 1), destination.operand(dest_load ? 0 : 1));
  if (relation == AliasResult::NoAlias) return {DependenceKind::Independent, false};
  if (relation != AliasResult::MustAlias || source.memoryType() != destination.memoryType())
    return {DependenceKind::Unknown, carried};
  return {source_store ? (dest_store ? DependenceKind::Output : DependenceKind::Flow) : DependenceKind::Anti, carried};
}
} // namespace nvc::middle
