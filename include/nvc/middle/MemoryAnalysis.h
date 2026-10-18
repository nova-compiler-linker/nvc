#pragma once

#include "nvc/ir/IR.h"
#include <map>

namespace nvc::middle {

enum class AliasResult { NoAlias, MayAlias, MustAlias };

// Snapshot queries reject mutations. No ranges/GEP or target layout are assumed.
class BasicAliasAnalysis final {
public:
  explicit BasicAliasAnalysis(ir::Function& function)
      : function_(function), revision_(function.revision()) {}
  bool fresh() const noexcept { return function_.revision() == revision_; }
  AliasResult alias(const ir::Value& left, const ir::Value& right) const;
  bool isLocalNonEscaping(const ir::Value& address) const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  void requireFresh() const;
  void requirePointer(const ir::Value& value) const;
};

enum class MemoryDependencyKind { NonMemory, Definition, Clobber, NonLocal, Unknown };
struct MemoryDependency {
  MemoryDependencyKind kind = MemoryDependencyKind::Unknown;
  const ir::Instruction* instruction = nullptr;
};
class MemoryDependenceAnalysis final {
public:
  MemoryDependenceAnalysis(ir::Function& function, const BasicAliasAnalysis& aliases);
  bool fresh() const noexcept { return function_.revision() == revision_; }
  MemoryDependency dependency(const ir::Instruction& instruction) const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  std::map<const ir::Instruction*, MemoryDependency> dependencies_;
};

} // namespace nvc::middle
