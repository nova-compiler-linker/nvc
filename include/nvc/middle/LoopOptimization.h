#pragma once

#include "nvc/middle/Loops.h"

namespace nvc::middle {

// Split all edges from selected predecessors, preserving their phi multiplicity.
ir::BasicBlock& splitPredecessors(ir::Function& function, ir::BasicBlock& target,
                                 const std::vector<const ir::BasicBlock*>& predecessors);
std::size_t simplifyLoops(ir::Function& function, FunctionAnalysisManager& analyses);

} // namespace nvc::middle
