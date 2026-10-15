#include "nvc/middle/Loops.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;
bool NaturalLoop::contains(const BasicBlock& block) const {
  return std::find(blocks.begin(), blocks.end(), &block) != blocks.end();
}
LoopInfo::LoopInfo(Function& function, const DominatorTree& dominators)
    : function_(function), revision_(function.cfgRevision()) {
  const auto count = function.blocks().size();
  std::map<std::size_t, std::set<std::size_t>> members;
  for (std::size_t b = 0; b < count; ++b) {
    const auto& block = *function.blocks()[b];
    if (!dominators.reachable(block)) continue;
    for (const auto* header : dominators.successors(block)) {
      if (!dominators.dominates(*header, block)) continue;
      const auto h = dominators.indexOf(*header);
      auto& body = members[h]; body.insert(h);
      std::vector<std::size_t> work;
      if (body.insert(b).second) work.push_back(b);
      while (!work.empty()) {
        const auto current = work.back(); work.pop_back();
        for (const auto* predecessor : dominators.predecessors(*function.blocks()[current])) {
          if (!dominators.reachable(*predecessor)) continue;
          const auto p = dominators.indexOf(*predecessor);
          if (body.insert(p).second && p != h) work.push_back(p);
        }
      }
    }
  }
  for (const auto& entry : members) {
    NaturalLoop loop; loop.header = function.blocks()[entry.first].get();
    for (auto member : entry.second) loop.blocks.push_back(function.blocks()[member].get());
    std::set<std::size_t> exits, latches, exiting;
    for (const auto* block : loop.blocks) {
      for (const auto* successor : dominators.successors(*block)) {
        if (successor == loop.header) { latches.insert(dominators.indexOf(*block)); ++loop.backedge_count; }
        if (!loop.contains(*successor)) {
          exits.insert(dominators.indexOf(*successor)); exiting.insert(dominators.indexOf(*block));
        }
      }
    }
    for (auto b : latches) loop.latches.push_back(function.blocks()[b].get());
    for (auto b : exits) loop.exit_blocks.push_back(function.blocks()[b].get());
    for (auto b : exiting) loop.exiting_blocks.push_back(function.blocks()[b].get());
    std::set<const BasicBlock*> outside;
    for (const auto* predecessor : dominators.predecessors(*loop.header))
      if (!loop.contains(*predecessor)) outside.insert(predecessor);
    if (outside.size() == 1 && dominators.successors(**outside.begin()).size() == 1)
      loop.preheader = *outside.begin();
    loop.dedicated_exits = true;
    for (const auto* exit : loop.exit_blocks)
      for (const auto* predecessor : dominators.predecessors(*exit))
        if (!loop.contains(*predecessor)) loop.dedicated_exits = false;
    loops_.push_back(std::move(loop));
  }
  for (std::size_t child = 0; child < loops_.size(); ++child) {
    std::size_t smallest = count + 1;
    for (std::size_t parent = 0; parent < loops_.size(); ++parent) {
      if (parent == child || loops_[parent].blocks.size() <= loops_[child].blocks.size()) continue;
      const bool encloses = std::all_of(loops_[child].blocks.begin(), loops_[child].blocks.end(),
                                       [&](const auto* block) { return loops_[parent].contains(*block); });
      if (encloses && loops_[parent].blocks.size() < smallest) {
        smallest = loops_[parent].blocks.size(); loops_[child].parent = parent;
      }
    }
  }
  for (std::size_t i = 0; i < loops_.size(); ++i) {
    auto p = loops_[i].parent;
    if (p != static_cast<std::size_t>(-1)) loops_[p].children.push_back(i);
    while (p != static_cast<std::size_t>(-1)) { ++loops_[i].depth; p = loops_[p].parent; }
  }
}
void LoopInfo::requireFresh() const {
  if (!fresh()) throw std::logic_error("loop analysis invalidated by CFG mutation");
}
const std::vector<NaturalLoop>& LoopInfo::loops() const { requireFresh(); return loops_; }
const NaturalLoop* LoopInfo::loopFor(const BasicBlock& block) const {
  requireFresh();
  if (&block.function() != &function_) throw std::invalid_argument("loop query belongs to another function");
  const NaturalLoop* result = nullptr;
  for (const auto& loop : loops_)
    if (loop.contains(block) && (!result || loop.depth > result->depth)) result = &loop;
  return result;
}

} // namespace nvc::middle
