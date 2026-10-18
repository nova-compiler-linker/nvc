#pragma once

#include "nvc/ir/IR.h"

#include <string>

namespace nvc::ir {

// Refuses invalid modules. Emits only the currently implemented IR subset.
std::string print(const Module& module);

} // namespace nvc::ir
