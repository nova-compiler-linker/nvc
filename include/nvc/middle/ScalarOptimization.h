#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {
// Returns an existing value/constant when simplifiable; may canonicalize operands.
ir::Value* simplifyInstruction(ir::Instruction& instruction, bool& changed);
bool evaluateIntegerComparison(ir::Predicate predicate, std::uint64_t left, std::uint64_t right, unsigned bits);
std::size_t combineInstructions(ir::Function& function);
std::size_t propagateSparseConstants(ir::Function& function, FunctionAnalysisManager& analyses);
std::size_t eliminateRedundantValues(ir::Function& function, FunctionAnalysisManager& analyses);
std::size_t reassociateExpressions(ir::Function& function);
} // namespace nvc::middle
