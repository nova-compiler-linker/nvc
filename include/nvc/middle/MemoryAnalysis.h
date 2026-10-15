#pragma once

#include "nvc/ir/IR.h"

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

} // namespace nvc::middle
