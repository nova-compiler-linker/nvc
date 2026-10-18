#include "nvc/middle/CallGraph.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;
CallGraph::CallGraph(Module& module) : module_(module) {
  for (const auto& function : module.functions()) {
    indices_[function.get()] = functions_.size(); functions_.push_back(function.get());
    revisions_.push_back(function->revision()); nodes_.push_back({function.get(), {}, {}, false, false});
  }
  const auto count = functions_.size();
  std::vector<std::set<std::size_t>> edges(count), reverse(count);
  for (std::size_t f = 0; f < count; ++f) {
    const auto& function = *functions_[f];
    nodes_[f].external_caller = function.linkage() == Linkage::External;
    for (const auto* use : function.uses())
      if (use->user().opcode() != Opcode::Call || &use->user().operandUse(0) != use)
        nodes_[f].external_caller = true;
    for (const auto& block : function.blocks())
      for (const auto& instruction : block->instructions())
        if (instruction->opcode() == Opcode::IndirectCall) nodes_[f].calls_external = true;
        else if (instruction->opcode() == Opcode::Call) {
          const auto& callee = static_cast<const Function&>(instruction->operand(0));
          const auto c = indices_.at(&callee); edges[f].insert(c); reverse[c].insert(f);
          if (callee.isDeclaration()) nodes_[f].calls_external = true;
        }
  }
  std::vector<std::vector<std::size_t>> adjacency(count);
  for (std::size_t f = 0; f < count; ++f) {
    for (auto c : edges[f]) { nodes_[f].callees.push_back(functions_[c]); adjacency[f].push_back(c); }
    for (auto c : reverse[f]) nodes_[f].callers.push_back(functions_[c]);
  }
  std::vector<bool> seen(count, false); std::vector<std::size_t> finish;
  for (std::size_t root = 0; root < count; ++root) {
    if (seen[root]) continue;
    std::vector<std::pair<std::size_t, std::size_t>> work{{root, 0}}; seen[root] = true;
    while (!work.empty()) {
      auto& frame = work.back();
      if (frame.second == adjacency[frame.first].size()) { finish.push_back(frame.first); work.pop_back(); continue; }
      const auto next = adjacency[frame.first][frame.second++];
      if (!seen[next]) { seen[next] = true; work.push_back({next, 0}); }
    }
  }
  std::fill(seen.begin(), seen.end(), false);
  for (auto root = finish.rbegin(); root != finish.rend(); ++root) {
    if (seen[*root]) continue;
    std::set<std::size_t> component; std::vector<std::size_t> work{*root}; seen[*root] = true;
    while (!work.empty()) {
      const auto f = work.back(); work.pop_back(); component.insert(f);
      for (auto c : reverse[f]) if (!seen[c]) { seen[c] = true; work.push_back(c); }
    }
    components_.emplace_back();
    for (auto f : component) components_.back().push_back(functions_[f]);
  }
}
bool CallGraph::fresh() const noexcept {
  if (module_.functions().size() != functions_.size()) return false;
  for (std::size_t f = 0; f < functions_.size(); ++f)
    if (module_.functions()[f].get() != functions_[f] || module_.functions()[f]->revision() != revisions_[f]) return false;
  return true;
}
void CallGraph::requireFresh() const {
  if (!fresh()) throw std::logic_error("call graph invalidated by module mutation");
}
const CallGraphNode& CallGraph::node(const Function& function) const {
  requireFresh(); const auto found = indices_.find(&function);
  if (found == indices_.end()) throw std::invalid_argument("function is outside call graph");
  return nodes_[found->second];
}
const std::vector<std::vector<const Function*>>& CallGraph::components() const { requireFresh(); return components_; }
bool CallGraph::recursive(const Function& function) const {
  const auto& entry = node(function);
  if (std::find(entry.callees.begin(), entry.callees.end(), &function) != entry.callees.end()) return true;
  for (const auto& component : components_)
    if (component.size() > 1 && std::find(component.begin(), component.end(), &function) != component.end()) return true;
  return false;
}
std::shared_ptr<const CallGraph> ModuleAnalysisManager::callGraph() {
  if (!call_graph_ || !call_graph_->fresh()) call_graph_ = std::make_shared<CallGraph>(module_);
  return call_graph_;
}
} // namespace nvc::middle
