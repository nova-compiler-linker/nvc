#pragma once

#include "nvc/middle/CallGraph.h"
#include "nvc/middle/Dominators.h"

namespace nvc::middle {
std::size_t inferFunctionAttributes(ir::Module& module, ModuleAnalysisManager& analyses);
std::size_t propagateInterproceduralConstants(ir::Module& module, FunctionAnalysisManager& functions,
                                             ModuleAnalysisManager& modules);
std::size_t inlineSmallFunctions(ir::Module& module, ModuleAnalysisManager& analyses);
std::size_t eliminateTailRecursion(ir::Function& function);
std::size_t eliminateDeadArguments(ir::Module& module, ModuleAnalysisManager& analyses);
} // namespace nvc::middle
