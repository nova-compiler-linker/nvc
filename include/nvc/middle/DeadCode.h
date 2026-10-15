#pragma once

#include "nvc/ir/IR.h"

namespace nvc::middle {

// Unknown calls, stores, volatile reads and all terminators are observable roots.
bool hasObservableEffect(const ir::Instruction& instruction) noexcept;
std::size_t eliminateDeadCode(ir::Function& function);

} // namespace nvc::middle
