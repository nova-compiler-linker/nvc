#pragma once

#include "nvc/ir/IR.h"

namespace nvc::middle {
std::size_t stripDeadDebugInfo(ir::Module& module);
std::size_t nameInstructions(ir::Module& module);
} // namespace nvc::middle
