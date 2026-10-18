#include "nvc/middle/PostDominators.h"
#include "nvc/middle/Dominators.h"

#include <algorithm>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;

PostDominatorTree::PostDominatorTree(Function& function)
    : function_(function), revision_(function.cfgRevision()) {
  DominatorTree cfg(function);
  const auto count = function.blocks().size();
  std::vector<std::vector<std::size_t>> successors(count);
  reaches_exit_.assign(count, false);
  std::vector<std::size_t> work;
  for (std::size_t b = 0; b < count; ++b) {
    indices_[function.blocks()[b].get()] = b;
    for (const auto* next : cfg.successors(*function.blocks()[b])) successors[b].push_back(cfg.indexOf(*next));
    if (successors[b].empty()) { reaches_exit_[b] = true; work.push_back(b); }
  }
  while (!work.empty()) {
    const auto b = work.back(); work.pop_back();
    for (const auto* previous : cfg.predecessors(*function.blocks()[b])) {
      const auto p = cfg.indexOf(*previous);
      if (!reaches_exit_[p]) { reaches_exit_[p] = true; work.push_back(p); }
    }
  }
  for (std::size_t b = 0; b < count; ++b)
    if (successors[b].empty() || !reaches_exit_[b]) successors[b].push_back(count);

  postdominators_.assign(count + 1, std::vector<bool>(count + 1, true));
  postdominators_[count].assign(count + 1, false);
  postdominators_[count][count] = true;
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t b = count; b-- > 0;) {
      std::vector<bool> next(count + 1, true);
      for (const auto successor : successors[b])
        for (std::size_t d = 0; d <= count; ++d) next[d] = next[d] && postdominators_[successor][d];
      next[b] = true;
      if (next != postdominators_[b]) { postdominators_[b] = std::move(next); changed = true; }
    }
  }
  immediate_.assign(count, nullptr);
  for (std::size_t b = 0; b < count; ++b) {
    std::size_t best_depth = 0;
    for (std::size_t d = 0; d <= count; ++d) {
      if (b == d || !postdominators_[b][d]) continue;
      const auto depth = static_cast<std::size_t>(std::count(postdominators_[d].begin(),
                                                            postdominators_[d].end(), true));
      if (depth > best_depth) {
        best_depth = depth;
        immediate_[b] = d == count ? nullptr : function.blocks()[d].get();
      }
    }
    if (!immediate_[b]) roots_.push_back(function.blocks()[b].get());
  }
}
std::size_t PostDominatorTree::indexOf(const BasicBlock& block) const {
  if (!fresh()) throw std::logic_error("postdominator snapshot invalidated by CFG mutation");
  const auto found = indices_.find(&block);
  if (found == indices_.end()) throw std::invalid_argument("block is outside postdominator tree");
  return found->second;
}
bool PostDominatorTree::canReachExit(const BasicBlock& block) const { return reaches_exit_[indexOf(block)]; }
bool PostDominatorTree::postDominates(const BasicBlock& definition, const BasicBlock& use) const {
  return postdominators_[indexOf(use)][indexOf(definition)];
}
const BasicBlock* PostDominatorTree::immediatePostDominator(const BasicBlock& block) const {
  return immediate_[indexOf(block)];
}
const std::vector<const BasicBlock*>& PostDominatorTree::roots() const {
  if (!fresh()) throw std::logic_error("postdominator snapshot invalidated by CFG mutation");
  return roots_;
}

} // namespace nvc::middle
