#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {

struct Mem2RegResult {
  std::size_t promoted_allocas = 0;
  std::size_t inserted_phis = 0;
  bool changed() const noexcept { return promoted_allocas != 0; }
};

// Requires verified IR. Promotes initialized, nonescaping, nonvolatile entry slots.
// Unsafe/unsupported slots are preserved; no implicit zero or undef is introduced.
Mem2RegResult promoteMemoryToRegister(ir::Function& function, FunctionAnalysisManager& analyses);

} // namespace nvc::middle
