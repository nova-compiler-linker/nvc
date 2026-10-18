#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {

struct NaturalLoop {
  const ir::BasicBlock* header = nullptr;
  const ir::BasicBlock* preheader = nullptr;
  std::vector<const ir::BasicBlock*> blocks, latches, exiting_blocks, exit_blocks;
  std::size_t parent = static_cast<std::size_t>(-1);
  std::vector<std::size_t> children;
  unsigned depth = 1;
  std::size_t backedge_count = 0;
  bool dedicated_exits = false;
  bool contains(const ir::BasicBlock& block) const;
  bool simplified() const { return preheader && latches.size() == 1 && backedge_count == 1 && dedicated_exits; }
};

// Only natural loops whose header dominates their reachable body are represented.
// Irreducible cycles are not invented into a loop hierarchy.
class LoopInfo final {
public:
  LoopInfo(ir::Function& function, const DominatorTree& dominators);
  bool fresh() const noexcept { return function_.cfgRevision() == revision_; }
  const std::vector<NaturalLoop>& loops() const;
  const NaturalLoop* loopFor(const ir::BasicBlock& block) const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  std::vector<NaturalLoop> loops_;
  void requireFresh() const;
};

} // namespace nvc::middle
