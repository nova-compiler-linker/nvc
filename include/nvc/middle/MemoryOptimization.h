#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {
std::size_t eliminateDeadStores(ir::Function& function, FunctionAnalysisManager& analyses);
} // namespace nvc::middle
