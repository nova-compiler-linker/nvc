#pragma once

#include "nvc/middle/CallGraph.h"
#include "nvc/middle/Dominators.h"

namespace nvc::middle {
std::size_t inferFunctionAttributes(ir::Module& module, ModuleAnalysisManager& analyses);
std::size_t propagateInterproceduralConstants(ir::Module& module, FunctionAnalysisManager& functions,
                                             ModuleAnalysisManager& modules);
} // namespace nvc::middle
