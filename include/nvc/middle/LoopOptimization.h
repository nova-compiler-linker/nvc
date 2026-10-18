#pragma once

#include "nvc/middle/Loops.h"

namespace nvc::middle {

// Split all edges from selected predecessors, preserving their phi multiplicity.
ir::BasicBlock& splitPredecessors(ir::Function& function, ir::BasicBlock& target,
                                 const std::vector<const ir::BasicBlock*>& predecessors);
std::size_t simplifyLoops(ir::Function& function, FunctionAnalysisManager& analyses);
// Rotates canonical two-block loops with a pure compare header.
std::size_t rotateLoops(ir::Function& function, FunctionAnalysisManager& analyses);
std::size_t hoistLoopInvariants(ir::Function& function, FunctionAnalysisManager& analyses);
std::size_t simplifyInductionVariables(ir::Function& function, FunctionAnalysisManager& analyses);
std::size_t unrollSmallLoops(ir::Function& function, FunctionAnalysisManager& analyses);

} // namespace nvc::middle
