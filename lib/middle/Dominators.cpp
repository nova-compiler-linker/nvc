#include "nvc/middle/Dominators.h"
#include "nvc/middle/Loops.h"
#include "nvc/middle/ScalarEvolution.h"
#include "nvc/middle/DependenceAnalysis.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;

DominatorTree::DominatorTree(Function& function)
    : function_(function), cfg_revision_(function.cfgRevision()) {
  if (function.isDeclaration() || function.blocks().empty())
    throw std::invalid_argument("domtree requires a nonempty function definition");
  for (const auto& block : function.blocks()) {
    indices_[block.get()] = blocks_.size();
    blocks_.push_back(block.get());
  }
  const auto count = blocks_.size();
  predecessors_.resize(count);
  successors_.resize(count);
  children_.resize(count);
  frontiers_.resize(count);
  immediate_.assign(count, nullptr);
  for (std::size_t b = 0; b < count; ++b) {
    const auto& block = *blocks_[b];
    if (!block.terminated()) throw std::invalid_argument("domtree requires terminated blocks");
    const auto& terminator = *block.instructions().back();
    auto edge = [&](std::size_t operand) {
      if (terminator.operand(operand).kind() != ValueKind::BasicBlock)
        throw std::invalid_argument("CFG target is not a block");
      const auto* target = static_cast<const BasicBlock*>(&terminator.operand(operand));
      auto found = indices_.find(target);
      if (found == indices_.end()) throw std::invalid_argument("CFG target is in another function");
      successors_[b].push_back(target);
      predecessors_[found->second].push_back(&block);
    };
    if (terminator.opcode() == Opcode::Br) {
      if (terminator.operandCount() != 1) throw std::invalid_argument("invalid branch arity");
      edge(0);
    } else if (terminator.opcode() == Opcode::CondBr) {
      if (terminator.operandCount() != 3) throw std::invalid_argument("invalid branch arity");
      edge(1);
      edge(2);
    }
  }
  if (!predecessors_[0].empty()) throw std::invalid_argument("entry block has predecessors");

  reachable_.assign(count, false);
  std::vector<std::size_t> work{0};
  while (!work.empty()) {
    const auto b = work.back();
    work.pop_back();
    if (reachable_[b]) continue;
    reachable_[b] = true;
    for (const auto* next : successors_[b]) work.push_back(indices_.at(next));
  }

  // Reverse postorder of the reachable CFG. Entry has RPO number 0.
  std::vector<std::size_t> rpo;
  rpo.reserve(count);
  {
    std::vector<bool> visited(count, false);
    std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
    visited[0] = true;
    while (!stack.empty()) {
      auto& [b, next] = stack.back();
      if (next < successors_[b].size()) {
        const auto successor = indices_.at(successors_[b][next++]);
        if (!visited[successor]) {
          visited[successor] = true;
          stack.push_back({successor, 0});
        }
      } else {
        rpo.push_back(b);
        stack.pop_back();
      }
    }
    std::reverse(rpo.begin(), rpo.end());
  }
  constexpr std::size_t invalid = static_cast<std::size_t>(-1);
  std::vector<std::size_t> rpo_number(count, invalid);
  for (std::size_t i = 0; i < rpo.size(); ++i) rpo_number[rpo[i]] = i;

  // Cooper-Harvey-Kennedy iterative immediate dominators.
  std::vector<std::size_t> idom(count, invalid);
  idom[0] = 0;
  auto intersect = [&](std::size_t a, std::size_t b) {
    while (a != b) {
      while (rpo_number[a] > rpo_number[b]) {
        if (idom[a] == invalid) return b;
        a = idom[a];
      }
      while (rpo_number[b] > rpo_number[a]) {
        if (idom[b] == invalid) return a;
        b = idom[b];
      }
    }
    return a;
  };
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t i = 1; i < rpo.size(); ++i) {
      const auto b = rpo[i];
      std::size_t next = invalid;
      for (const auto* predecessor : predecessors_[b]) {
        const auto p = indices_.at(predecessor);
        if (!reachable_[p] || idom[p] == invalid) continue;
        next = next == invalid ? p : intersect(p, next);
      }
      if (next != invalid && idom[b] != next) {
        idom[b] = next;
        changed = true;
      }
    }
  }

  for (std::size_t b = 1; b < count; ++b) {
    if (!reachable_[b]) continue;
    if (idom[b] == invalid)
      throw std::logic_error("reachable block has no immediate dominator");
    immediate_[b] = blocks_[idom[b]];
    children_[idom[b]].push_back(blocks_[b]);
  }

  // Euler-tour intervals over the dominator tree give O(1) dominance queries.
  preorder_.assign(count, 0);
  postorder_.assign(count, 0);
  {
    std::size_t clock = 0;
    std::vector<std::pair<std::size_t, bool>> stack{{0, false}};
    while (!stack.empty()) {
      const auto [b, exiting] = stack.back();
      stack.pop_back();
      if (exiting) {
        postorder_[b] = ++clock;
      } else {
        preorder_[b] = ++clock;
        stack.push_back({b, true});
        const auto& children = children_[b];
        for (auto child = children.rbegin(); child != children.rend(); ++child)
          stack.push_back({indices_.at(*child), false});
      }
    }
  }

  std::vector<std::set<std::size_t>> frontier_indices(count);
  for (std::size_t b = 1; b < count; ++b) {
    if (!reachable_[b]) continue;
    std::set<std::size_t> unique_predecessors;
    for (const auto* predecessor : predecessors_[b])
      if (reachable_[indices_.at(predecessor)]) unique_predecessors.insert(indices_.at(predecessor));
    if (unique_predecessors.size() < 2) continue;
    const auto stop = idom[b];
    for (const auto p : unique_predecessors) {
      auto runner = p;
      while (runner != stop && runner != invalid) {
        frontier_indices[runner].insert(b);
        runner = idom[runner];
      }
    }
  }
  for (std::size_t b = 0; b < count; ++b)
    for (const auto f : frontier_indices[b]) frontiers_[b].push_back(blocks_[f]);
}

bool DominatorTree::fresh() const noexcept { return function_.cfgRevision() == cfg_revision_; }
std::size_t DominatorTree::indexOf(const BasicBlock& block) const {
  if (!fresh()) throw std::logic_error("dominator snapshot invalidated by CFG mutation");
  auto found = indices_.find(&block);
  if (found == indices_.end()) throw std::invalid_argument("block is not in this dominator tree");
  return found->second;
}
bool DominatorTree::reachable(const BasicBlock& block) const { return reachable_[indexOf(block)]; }
bool DominatorTree::dominates(const BasicBlock& definition, const BasicBlock& use) const {
  const auto d = indexOf(definition), u = indexOf(use);
  // Unreachable uses are vacuously dominated, matching the verifier convention.
  if (!reachable_[u]) return true;
  if (!reachable_[d]) return false;
  return preorder_[d] <= preorder_[u] && postorder_[u] <= postorder_[d];
}
const BasicBlock* DominatorTree::immediateDominator(const BasicBlock& block) const {
  return immediate_[indexOf(block)];
}
const std::vector<const BasicBlock*>& DominatorTree::predecessors(const BasicBlock& block) const {
  return predecessors_[indexOf(block)];
}
const std::vector<const BasicBlock*>& DominatorTree::successors(const BasicBlock& block) const {
  return successors_[indexOf(block)];
}
const std::vector<const BasicBlock*>& DominatorTree::children(const BasicBlock& block) const {
  return children_[indexOf(block)];
}
const std::vector<const BasicBlock*>& DominatorTree::frontier(const BasicBlock& block) const {
  return frontiers_[indexOf(block)];
}

std::shared_ptr<const DominatorTree> FunctionAnalysisManager::dominatorTree(Function& function) {
  if (&function.module() != &module_)
    throw std::invalid_argument("analysis manager cannot analyze another module");
  auto& cached = dominators_[&function];
  if (!cached || !cached->fresh()) {
    cached = std::make_shared<DominatorTree>(function);
    ++build_counts_[&function];
  }
  return cached;
}
void FunctionAnalysisManager::invalidate(Function& function, bool preserves_cfg) {
  if (&function.module() != &module_)
    throw std::invalid_argument("analysis manager cannot invalidate another module");
  if (!preserves_cfg) { dominators_.erase(&function); postdominators_.erase(&function); loops_.erase(&function); }
  aliases_.erase(&function);
  memory_.erase(&function);
  scalar_.erase(&function);
  dependence_.erase(&function);
}
std::shared_ptr<const BasicAliasAnalysis> FunctionAnalysisManager::basicAliasAnalysis(Function& function) {
  if (&function.module() != &module_)
    throw std::invalid_argument("analysis manager cannot analyze another module");
  auto& cached = aliases_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<BasicAliasAnalysis>(function);
  return cached;
}
std::shared_ptr<const MemoryDependenceAnalysis> FunctionAnalysisManager::memoryDependence(Function& function) {
  const auto aliases = basicAliasAnalysis(function);
  auto& cached = memory_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<MemoryDependenceAnalysis>(function, *aliases);
  return cached;
}
std::shared_ptr<const PostDominatorTree> FunctionAnalysisManager::postDominatorTree(Function& function) {
  if (&function.module() != &module_) throw std::invalid_argument("analysis manager module mismatch");
  auto& cached = postdominators_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<PostDominatorTree>(function);
  return cached;
}
std::shared_ptr<const LoopInfo> FunctionAnalysisManager::loopInfo(Function& function) {
  const auto dominators = dominatorTree(function);
  auto& cached = loops_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<LoopInfo>(function, *dominators);
  return cached;
}
std::shared_ptr<const ScalarEvolution> FunctionAnalysisManager::scalarEvolution(Function& function) {
  const auto loops = loopInfo(function);
  auto& cached = scalar_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<ScalarEvolution>(function, *loops);
  return cached;
}
std::shared_ptr<const DependenceAnalysis> FunctionAnalysisManager::dependenceAnalysis(Function& function) {
  const auto aliases = basicAliasAnalysis(function);
  const auto loops = loopInfo(function);
  auto& cached = dependence_[&function];
  if (!cached || !cached->fresh()) cached = std::make_shared<DependenceAnalysis>(function, aliases, loops);
  return cached;
}
std::size_t FunctionAnalysisManager::dominatorBuildCount(const Function& function) const {
  auto found = build_counts_.find(&function);
  return found == build_counts_.end() ? 0 : found->second;
}

} // namespace nvc::middle
