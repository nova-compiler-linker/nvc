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
  // Wall-clock cost of this pass body, including any verification the pass
  // performs itself. Zero unless the pipeline was run through the timed API.
  double milliseconds = 0;
  // Wall-clock cost of the mandatory post-pass IR verification.
  double verification_milliseconds = 0;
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
  // True when the module was verified after the final mutation, so delivery can
  // print without another full verification.
  bool output_verified = false;
  // Cost of the entry verification that every pipeline run performs.
  double input_verification_milliseconds = 0;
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
  // Same pipeline with per-pass and per-verification wall-clock timing.
  PipelineResult runTimed(ir::Module& module) const;
  // Debug aid: verify the whole module after every pass. Final delivery
  // verification is always the caller's responsibility.
  void setVerifyEachPass(bool value) { verify_each_pass_ = value; }
  static const std::vector<std::string_view>& retainedNames();
  static const std::vector<std::string_view>& implementedNames();

private:
  PipelineResult execute(ir::Module& module, bool timed) const;
  std::vector<std::string> pipeline_;
  std::optional<std::vector<std::string>> exports_;
  bool verify_each_pass_ = true;
};

} // namespace nvc::middle
