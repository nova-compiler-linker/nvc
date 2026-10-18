#pragma once

#include "nvc/ir/IR.h"

namespace nvc::middle {
std::size_t optimizeGlobals(ir::Module& module);
std::size_t mergeConstants(ir::Module& module);
std::size_t internalizeSymbols(ir::Module& module, const std::vector<std::string>& exports);
} // namespace nvc::middle
