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
std::size_t nameInstructions(ir::Module& module) {
  std::size_t named = 0;
  for (const auto& function : module.functions()) {
    if (function->isDeclaration()) continue;
    std::set<std::string> used;
    auto reserve = [&](const ir::Value& value) { if (!value.localName().empty()) used.insert(value.localName()); };
    for (const auto& argument : function->arguments()) reserve(*argument);
    for (const auto& block : function->blocks()) {
      reserve(*block); for (const auto& instruction : block->instructions()) reserve(*instruction);
    }
    auto assign = [&](ir::Value& value, const char* prefix, std::size_t& next) {
      if (!value.localName().empty()) return;
      std::string name;
      do { name = std::string(prefix) + std::to_string(next++); } while (used.count(name));
      used.insert(name); value.setLocalName(std::move(name)); ++named;
    };
    std::size_t arg = 0, block_index = 0, instruction_index = 0;
    for (const auto& argument : function->arguments()) assign(*argument, "arg", arg);
    for (const auto& block : function->blocks()) {
      assign(*block, "bb", block_index);
      for (const auto& instruction : block->instructions())
        if (!instruction->type().isVoid()) assign(*instruction, "i", instruction_index);
    }
  }
  return named;
}
} // namespace nvc::middle
