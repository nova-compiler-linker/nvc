#pragma once

#include "nvc/ir/IR.h"
#include "nvc/middle/MemoryAnalysis.h"
#include "nvc/middle/PostDominators.h"

#include <map>
#include <memory>
#include <vector>

namespace nvc::middle {
class LoopInfo;
class ScalarEvolution;
class DependenceAnalysis;

// Snapshot of a definition's CFG. Queries reject snapshots after CFG mutation.
// Unreachable blocks have no immediate dominator/tree children/frontier.
class DominatorTree final {
public:
  explicit DominatorTree(ir::Function& function);
  bool fresh() const noexcept;
  std::uint64_t cfgRevision() const noexcept { return cfg_revision_; }
  std::size_t indexOf(const ir::BasicBlock& block) const;
  bool reachable(const ir::BasicBlock& block) const;
  bool dominates(const ir::BasicBlock& definition, const ir::BasicBlock& use) const;
  const ir::BasicBlock* immediateDominator(const ir::BasicBlock& block) const;
  const std::vector<const ir::BasicBlock*>& predecessors(const ir::BasicBlock& block) const;
  const std::vector<const ir::BasicBlock*>& successors(const ir::BasicBlock& block) const;
  const std::vector<const ir::BasicBlock*>& children(const ir::BasicBlock& block) const;
  const std::vector<const ir::BasicBlock*>& frontier(const ir::BasicBlock& block) const;

private:
  ir::Function& function_;
  std::uint64_t cfg_revision_;
  std::vector<const ir::BasicBlock*> blocks_;
  std::map<const ir::BasicBlock*, std::size_t> indices_;
  std::vector<bool> reachable_;
  // Dominator-tree preorder/postorder intervals: definition dominates use iff
  // [pre(use), post(use)] is contained in [pre(def), post(def)].
  std::vector<std::size_t> preorder_, postorder_;
  std::vector<const ir::BasicBlock*> immediate_;
  std::vector<std::vector<const ir::BasicBlock*>> predecessors_, successors_, children_, frontiers_;
};

// The module and its functions must outlive this manager and returned snapshots.
class FunctionAnalysisManager final {
public:
  explicit FunctionAnalysisManager(ir::Module& module) : module_(module) {}
  std::shared_ptr<const DominatorTree> dominatorTree(ir::Function& function);
  std::shared_ptr<const BasicAliasAnalysis> basicAliasAnalysis(ir::Function& function);
  std::shared_ptr<const MemoryDependenceAnalysis> memoryDependence(ir::Function& function);
  std::shared_ptr<const PostDominatorTree> postDominatorTree(ir::Function& function);
  std::shared_ptr<const LoopInfo> loopInfo(ir::Function& function);
  std::shared_ptr<const ScalarEvolution> scalarEvolution(ir::Function& function);
  std::shared_ptr<const DependenceAnalysis> dependenceAnalysis(ir::Function& function);
  void invalidate(ir::Function& function, bool preserves_cfg);
  void clear() {
    dominators_.clear(); postdominators_.clear(); loops_.clear();
    aliases_.clear(); memory_.clear(); scalar_.clear(); dependence_.clear(); build_counts_.clear();
  }
  std::size_t dominatorBuildCount(const ir::Function& function) const;

private:
  ir::Module& module_;
  std::map<const ir::Function*, std::shared_ptr<const DominatorTree>> dominators_;
  std::map<const ir::Function*, std::shared_ptr<const PostDominatorTree>> postdominators_;
  std::map<const ir::Function*, std::shared_ptr<const LoopInfo>> loops_;
  std::map<const ir::Function*, std::shared_ptr<const ScalarEvolution>> scalar_;
  std::map<const ir::Function*, std::shared_ptr<const DependenceAnalysis>> dependence_;
  std::map<const ir::Function*, std::shared_ptr<const BasicAliasAnalysis>> aliases_;
  std::map<const ir::Function*, std::shared_ptr<const MemoryDependenceAnalysis>> memory_;
  std::map<const ir::Function*, std::size_t> build_counts_;
};

} // namespace nvc::middle
