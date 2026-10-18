#pragma once

#include "nvc/middle/Loops.h"

namespace nvc::middle {

enum class DependenceKind { Independent, Flow, Anti, Output, Unknown };
struct Dependence {
  DependenceKind kind = DependenceKind::Unknown;
  bool loop_carried_possible = true;
};
class DependenceAnalysis final {
public:
  DependenceAnalysis(ir::Function& function, std::shared_ptr<const BasicAliasAnalysis> aliases,
                     std::shared_ptr<const LoopInfo> loops)
      : function_(function), revision_(function.revision()), aliases_(std::move(aliases)), loops_(std::move(loops)) {}
  bool fresh() const noexcept { return function_.revision() == revision_; }
  Dependence between(const ir::Instruction& source, const ir::Instruction& destination) const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  std::shared_ptr<const BasicAliasAnalysis> aliases_;
  std::shared_ptr<const LoopInfo> loops_;
};

} // namespace nvc::middle
