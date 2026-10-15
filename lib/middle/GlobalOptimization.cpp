#include "nvc/middle/GlobalOptimization.h"
#include <map>
#include <set>
#include <stdexcept>

namespace nvc::middle {
using namespace ir;
std::size_t optimizeGlobals(Module& module) {
  std::size_t changed = 0;
  std::vector<GlobalVariable*> unused;
  for (const auto& global : module.globals()) {
    if (!global->hasInitializer() || !global->valueType().isInteger() || global->linkage() != Linkage::Internal) continue;
    std::vector<Instruction*> loads, stores;
    bool readonly = true;
    for (const auto* use : global->uses()) {
      auto& user = use->user();
      if (user.isVolatile()) { readonly = false; break; }
      if (user.opcode() == Opcode::Load && &user.operand(0) == global.get()) loads.push_back(&user);
      else if (user.opcode() == Opcode::Store && &user.operand(1) == global.get() &&
               user.operand(0).kind() == ValueKind::ConstantInt &&
               static_cast<const ConstantInt&>(user.operand(0)).bits() == global->initializerBits()) stores.push_back(&user);
      else { readonly = false; break; }
    }
    if (!readonly) continue;
    auto& initializer = module.context().integer(global->valueType(), global->initializerBits());
    for (auto* load : loads) { load->replaceAllUsesWith(initializer); load->block().erase(*load); }
    for (auto* store : stores) store->block().erase(*store);
    const bool made_constant = global->setConstant(true);
    if (!loads.empty() || !stores.empty() || made_constant || global->uses().empty()) ++changed;
    if (global->uses().empty()) unused.push_back(global.get());
  }
  module.eraseGlobals(unused);
  return changed;
}
std::size_t mergeConstants(Module& module) {
  std::map<const Type*, std::map<std::uint64_t, GlobalVariable*>> representatives;
  std::vector<GlobalVariable*> removed;
  for (const auto& global : module.globals()) {
    if (!global->hasInitializer() || !global->valueType().isInteger() || global->linkage() != Linkage::Internal || !global->isConstant() || !global->unnamedAddress()) continue;
    auto& representative = representatives[&global->valueType()][global->initializerBits()];
    if (!representative) representative = global.get();
    else { global->replaceAllUsesWith(*representative); removed.push_back(global.get()); }
  }
  module.eraseGlobals(removed); return removed.size();
}
std::size_t internalizeSymbols(Module& module, const std::vector<std::string>& exports) {
  const std::set<std::string> preserved(exports.begin(), exports.end());
  std::set<std::string> known;
  for (const auto& function : module.functions()) known.insert(function->name());
  for (const auto& global : module.globals()) known.insert(global->name());
  for (const auto& name : preserved)
    if (!known.count(name)) throw std::invalid_argument("exported symbol is absent from module: " + name);
  std::size_t changed = 0;
  for (const auto& function : module.functions())
    if (!function->isDeclaration() && !preserved.count(function->name())) changed += function->setLinkage(Linkage::Internal);
  for (const auto& global : module.globals())
    if (global->hasInitializer() && !preserved.count(global->name())) changed += global->setLinkage(Linkage::Internal);
  return changed;
}
} // namespace nvc::middle
