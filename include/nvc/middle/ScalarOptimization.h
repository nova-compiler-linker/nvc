#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {
// Returns an existing value/constant when simplifiable; may canonicalize operands.
ir::Value* simplifyInstruction(ir::Instruction& instruction, bool& changed);
std::size_t combineInstructions(ir::Function& function);
} // namespace nvc::middle
