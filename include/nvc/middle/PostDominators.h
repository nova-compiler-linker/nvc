#pragma once

#include "nvc/ir/IR.h"
#include <map>

namespace nvc::middle {

// Virtual exit joins real exits and conservative roots in non-exiting regions.
class PostDominatorTree final {
public:
  explicit PostDominatorTree(ir::Function& function);
  bool fresh() const noexcept { return function_.cfgRevision() == revision_; }
  bool canReachExit(const ir::BasicBlock& block) const;
  bool postDominates(const ir::BasicBlock& definition, const ir::BasicBlock& use) const;
  // Null denotes the virtual exit (no unique real immediate postdominator).
  const ir::BasicBlock* immediatePostDominator(const ir::BasicBlock& block) const;
  const std::vector<const ir::BasicBlock*>& roots() const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  std::map<const ir::BasicBlock*, std::size_t> indices_;
  std::vector<std::vector<bool>> postdominators_;
  std::vector<bool> reaches_exit_;
  std::vector<const ir::BasicBlock*> immediate_, roots_;
  std::size_t indexOf(const ir::BasicBlock& block) const;
};

} // namespace nvc::middle
