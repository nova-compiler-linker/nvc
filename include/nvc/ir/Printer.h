#pragma once

#include "nvc/ir/IR.h"

#include <string>

namespace nvc::ir {

// Refuses invalid modules. Emits only the currently implemented IR subset.
// Callers that already verified the module can pass verify_first=false.
std::string print(const Module& module, bool verify_first = true);

} // namespace nvc::ir
