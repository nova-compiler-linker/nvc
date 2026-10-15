#pragma once

#include "nvc/ir/IR.h"

#include <string>
#include <string_view>
#include <optional>
#include <vector>

namespace nvc::middle {

struct PassExecution {
  std::string name;
  bool changed = false;
  std::size_t promoted_allocas = 0;
  std::size_t inserted_phis = 0;
  std::size_t removed_instructions = 0;
  std::size_t removed_functions = 0;
  std::size_t scalarized_allocas = 0;
  std::size_t changed_loops = 0;
  std::size_t hoisted_instructions = 0;
  std::size_t rewritten_instructions = 0;
  std::size_t changed_symbols = 0;
  std::size_t removed_globals = 0;
};
struct PipelineResult {
  bool changed = false;
  std::vector<PassExecution> executions;
};

class PassManager final {
public:
  // Accepts the recorded name with or without one leading '-'.
  // Retained-but-unimplemented and unknown names are both explicitly rejected.
  void add(std::string_view name);
  // A complete, explicit export set is mandatory for internalize; empty is deliberate.
  void setExportedSymbols(std::vector<std::string> symbols) { exports_ = std::move(symbols); }
  PipelineResult run(ir::Module& module) const;
  static const std::vector<std::string_view>& retainedNames();
  static const std::vector<std::string_view>& implementedNames();

private:
  std::vector<std::string> pipeline_;
  std::optional<std::vector<std::string>> exports_;
};

} // namespace nvc::middle
