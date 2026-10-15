#include "nvc/middle/MemoryAnalysis.h"

#include <stdexcept>

namespace nvc::middle {
using namespace ir;
namespace {
bool isAlloca(const Value& value) {
  return value.kind() == ValueKind::Instruction &&
         static_cast<const Instruction&>(value).opcode() == Opcode::Alloca;
}
}
void BasicAliasAnalysis::requireFresh() const {
  if (!fresh()) throw std::logic_error("alias analysis invalidated by IR mutation");
}
void BasicAliasAnalysis::requirePointer(const Value& value) const {
  if (value.type().kind() != TypeKind::Pointer || &value.type().context() != &function_.type().context())
    throw std::invalid_argument("alias query requires pointers in the function context");
  if (value.kind() == ValueKind::Instruction &&
      &static_cast<const Instruction&>(value).block().function() != &function_)
    throw std::invalid_argument("alias query instruction belongs to another function");
  if (value.kind() == ValueKind::Argument &&
      &static_cast<const Argument&>(value).function() != &function_)
    throw std::invalid_argument("alias query argument belongs to another function");
  if (value.kind() == ValueKind::Function &&
      &static_cast<const Function&>(value).module() != &function_.module())
    throw std::invalid_argument("alias query function belongs to another module");
}
bool BasicAliasAnalysis::isLocalNonEscaping(const Value& address) const {
  requireFresh(); requirePointer(address);
  if (!isAlloca(address)) return false;
  for (const auto* use : address.uses()) {
    const auto& user = use->user();
    if (user.opcode() == Opcode::Load && &user.operand(0) == &address) continue;
    if (user.opcode() == Opcode::Store && &user.operand(1) == &address &&
        &user.operand(0) != &address) continue;
    return false;
  }
  return true;
}
AliasResult BasicAliasAnalysis::alias(const Value& left, const Value& right) const {
  requireFresh(); requirePointer(left); requirePointer(right);
  if (&left == &right) return AliasResult::MustAlias;
  if (isAlloca(left) && isAlloca(right)) return AliasResult::NoAlias;
  if (isLocalNonEscaping(left) || isLocalNonEscaping(right)) return AliasResult::NoAlias;
  return AliasResult::MayAlias;
}

} // namespace nvc::middle
