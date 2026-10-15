#pragma once

#include "nvc/ir/IR.h"

namespace nvc::middle {

// Unknown calls, stores, volatile reads and all terminators are observable roots.
bool hasObservableEffect(const ir::Instruction& instruction) noexcept;
std::size_t eliminateDeadCode(ir::Function& function);
// Retains control flow (including infinite loops), but removes dead SSA cycles.
std::size_t eliminateAggressiveDeadCode(ir::Function& function);
std::size_t eliminateGlobalDeadCode(ir::Module& module);
std::size_t stripDeadPrototypes(ir::Module& module);

} // namespace nvc::middle
