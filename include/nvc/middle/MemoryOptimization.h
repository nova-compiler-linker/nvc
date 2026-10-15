#pragma once

#include "nvc/middle/Dominators.h"

namespace nvc::middle {
std::size_t eliminateDeadStores(ir::Function& function, FunctionAnalysisManager& analyses);
struct SROAResult {
  std::size_t scalarized_allocas = 0;
  std::size_t created_allocas = 0;
};
SROAResult scalarReplaceAggregates(ir::Function& function);
} // namespace nvc::middle
