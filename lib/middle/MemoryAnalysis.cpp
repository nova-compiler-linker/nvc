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
  if (value.kind() == ValueKind::GlobalVariable &&
      &static_cast<const GlobalVariable&>(value).module() != &function_.module())
    throw std::invalid_argument("alias query global belongs to another module");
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

MemoryDependenceAnalysis::MemoryDependenceAnalysis(Function& function,
                                                 const BasicAliasAnalysis& aliases)
    : function_(function), revision_(function.revision()) {
  for (const auto& block : function.blocks()) {
    const auto& instructions = block->instructions();
    for (std::size_t i = 0; i < instructions.size(); ++i) {
      const auto& query = *instructions[i];
      MemoryDependency result;
      const bool load = query.opcode() == Opcode::Load;
      const bool store = query.opcode() == Opcode::Store;
      if (!load && !store && query.opcode() != Opcode::Call) {
        dependencies_[&query] = {MemoryDependencyKind::NonMemory, nullptr};
        continue;
      }
      if (query.opcode() == Opcode::Call || query.isVolatile()) {
        dependencies_[&query] = {MemoryDependencyKind::Unknown, nullptr};
        continue;
      }
      const auto& address = query.operand(load ? 0 : 1);
      result.kind = block.get() == function.blocks().front().get()
                        ? MemoryDependencyKind::Unknown : MemoryDependencyKind::NonLocal;
      for (std::size_t j = i; j-- > 0;) {
        const auto& prior = *instructions[j];
        if (prior.opcode() == Opcode::Call || prior.isVolatile()) {
          result = {MemoryDependencyKind::Clobber, &prior}; break;
        }
        const bool prior_load = prior.opcode() == Opcode::Load;
        const bool prior_store = prior.opcode() == Opcode::Store;
        if (!prior_load && !prior_store) continue;
        const auto relation = aliases.alias(address, prior.operand(prior_load ? 0 : 1));
        if (relation == AliasResult::NoAlias) continue;
        // Reads cannot clobber reads; a matching earlier load can supply a value.
        if (load && prior_load && relation != AliasResult::MustAlias) continue;
        const bool exact = relation == AliasResult::MustAlias &&
                           query.memoryType() == prior.memoryType();
        result = {exact && (load || prior_store) ? MemoryDependencyKind::Definition
                                                : MemoryDependencyKind::Clobber, &prior};
        break;
      }
      dependencies_[&query] = result;
    }
  }
}
MemoryDependency MemoryDependenceAnalysis::dependency(const Instruction& instruction) const {
  if (!fresh()) throw std::logic_error("memory dependence invalidated by IR mutation");
  const auto found = dependencies_.find(&instruction);
  if (found == dependencies_.end()) throw std::invalid_argument("instruction is outside memory analysis");
  return found->second;
}

} // namespace nvc::middle
