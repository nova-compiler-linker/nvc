#pragma once

#include "nvc/ir/IR.h"
#include <map>

namespace nvc::middle {

struct CallGraphNode {
  const ir::Function* function = nullptr;
  std::vector<const ir::Function*> callees, callers;
  bool external_caller = false;
  bool calls_external = false;
};
class CallGraph final {
public:
  explicit CallGraph(ir::Module& module);
  bool fresh() const noexcept;
  const CallGraphNode& node(const ir::Function& function) const;
  const std::vector<std::vector<const ir::Function*>>& components() const;
  bool recursive(const ir::Function& function) const;
private:
  ir::Module& module_;
  std::vector<const ir::Function*> functions_;
  std::vector<std::uint64_t> revisions_;
  std::map<const ir::Function*, std::size_t> indices_;
  std::vector<CallGraphNode> nodes_;
  std::vector<std::vector<const ir::Function*>> components_;
  void requireFresh() const;
};
class ModuleAnalysisManager final {
public:
  explicit ModuleAnalysisManager(ir::Module& module) : module_(module) {}
  std::shared_ptr<const CallGraph> callGraph();
private:
  ir::Module& module_;
  std::shared_ptr<const CallGraph> call_graph_;
};

} // namespace nvc::middle
