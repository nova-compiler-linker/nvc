#pragma once

#include "nvc/ir/IR.h"

namespace nvc::middle {
std::size_t optimizeGlobals(ir::Module& module);
std::size_t mergeConstants(ir::Module& module);
} // namespace nvc::middle
