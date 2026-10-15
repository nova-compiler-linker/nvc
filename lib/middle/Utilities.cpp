#include "nvc/middle/Utilities.h"
#include <set>

namespace nvc::middle {
std::size_t stripDeadDebugInfo(ir::Module& module) {
  std::vector<ir::DebugId> work = module.debugRoots(); std::set<ir::DebugId> live;
  for (const auto& function : module.functions()) {
    if (function->debugInfo()) work.push_back(*function->debugInfo());
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions())
        work.insert(work.end(), instruction->debugReferences().begin(), instruction->debugReferences().end());
  }
  while (!work.empty()) {
    const auto id = work.back(); work.pop_back();
    if (!live.insert(id).second) continue;
    const auto& record = module.debugRecord(id);
    work.insert(work.end(), record.references.begin(), record.references.end());
  }
  std::vector<ir::DebugId> dead;
  for (const auto& record : module.debugRecords()) if (!live.count(record.id)) dead.push_back(record.id);
  module.eraseDebugRecords(dead); return dead.size();
}
} // namespace nvc::middle
