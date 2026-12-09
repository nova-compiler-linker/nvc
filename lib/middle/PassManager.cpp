#include "nvc/middle/PassManager.h"
#include "nvc/ir/Verifier.h"
#include "nvc/middle/Mem2Reg.h"
#include "nvc/middle/DeadCode.h"
#include "nvc/middle/MemoryOptimization.h"
#include "nvc/middle/LoopOptimization.h"
#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/CFGOptimization.h"
#include "nvc/middle/CallGraph.h"
#include "nvc/middle/Interprocedural.h"
#include "nvc/middle/GlobalOptimization.h"
#include "nvc/middle/Utilities.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace nvc::middle {
namespace {
using Clock = std::chrono::steady_clock;
double elapsedMilliseconds(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}
void requireVerified(const ir::Module& module, const std::string& phase) {
  const auto diagnostics = ir::verify(module);
  if (!diagnostics.empty())
    throw std::invalid_argument(phase + ": " + diagnostics.front().message);
}
} // namespace

const std::vector<std::string_view>& PassManager::retainedNames() {
  static const std::vector<std::string_view> names{
      "basic-aa", "basiccg", "domtree", "postdomtree", "loops", "scalar-evolution", "memdep", "da",
      "mem2reg", "instcombine", "simplifycfg", "sccp", "ipsccp", "gvn", "dce", "adce", "dse",
      "sroa", "licm", "loop-simplify", "loop-rotate", "indvars", "loop-unroll", "inline",
      "function-attrs", "globalopt", "globaldce", "deadargelim", "tailcallelim", "reassociate",
      "constmerge", "internalize", "strip-dead-prototypes", "strip-dead-debug-info", "verify", "instnamer"};
  return names;
}
const std::vector<std::string_view>& PassManager::implementedNames() {
  static const std::vector<std::string_view> names{
      "verify", "domtree", "mem2reg", "dce", "adce", "globaldce", "strip-dead-prototypes",
      "basic-aa", "memdep", "dse", "sroa", "postdomtree", "loops", "loop-simplify", "loop-rotate",
      "scalar-evolution", "da", "licm", "indvars", "loop-unroll", "instcombine", "simplifycfg", "sccp", "gvn", "reassociate", "basiccg", "function-attrs", "ipsccp", "inline", "tailcallelim", "globalopt", "deadargelim", "constmerge", "internalize", "strip-dead-debug-info", "instnamer"};
  return names;
}
void PassManager::add(std::string_view name) {
  if (!name.empty() && name.front() == '-') name.remove_prefix(1);
  const auto& implemented = implementedNames();
  if (std::find(implemented.begin(), implemented.end(), name) == implemented.end()) {
    const auto& retained = retainedNames();
    const bool known = std::find(retained.begin(), retained.end(), name) != retained.end();
    throw std::invalid_argument(std::string(known ? "retained pass is not implemented: " : "unknown pass: ") +
                                std::string(name));
  }
  pipeline_.emplace_back(name);
}
PipelineResult PassManager::run(ir::Module& module) const { return execute(module, false); }
PipelineResult PassManager::runTimed(ir::Module& module) const { return execute(module, true); }
PipelineResult PassManager::execute(ir::Module& module, bool timed) const {
  const bool verify_input = verify_each_pass_;
  const auto input_start = timed ? Clock::now() : Clock::time_point{};
  if (verify_input) requireVerified(module, "invalid pipeline input");
  const auto input_end = timed ? Clock::now() : Clock::time_point{};
  if (std::find(pipeline_.begin(), pipeline_.end(), "internalize") != pipeline_.end() && !exports_)
    throw std::invalid_argument("internalize requires an explicit complete export list");
  FunctionAnalysisManager analyses(module);
  ModuleAnalysisManager module_analyses(module);
  PipelineResult result;
  if (timed) result.input_verification_milliseconds = elapsedMilliseconds(input_start, input_end);
  for (const auto& name : pipeline_) {
    PassExecution execution;
    execution.name = name;
    const auto pass_start = timed ? Clock::now() : Clock::time_point{};
    bool verified_by_pass = false;
    result.output_verified = false;
    if (name == "verify") {
      requireVerified(module, "verify");
      verified_by_pass = true;
      result.output_verified = true;
    } else if (name == "instnamer") {
      execution.rewritten_instructions = nameInstructions(module); execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "strip-dead-debug-info") {
      execution.changed_symbols = stripDeadDebugInfo(module); execution.changed = execution.changed_symbols != 0;
    } else if (name == "internalize") {
      execution.changed_symbols = internalizeSymbols(module, *exports_); execution.changed = execution.changed_symbols != 0;
    } else if (name == "constmerge") {
      execution.removed_globals = mergeConstants(module); execution.changed = execution.removed_globals != 0;
    } else if (name == "deadargelim") {
      execution.changed_symbols = eliminateDeadArguments(module, module_analyses);
      execution.changed = execution.changed_symbols != 0;
    } else if (name == "globalopt") {
      const auto before = module.globals().size(); execution.changed_symbols = optimizeGlobals(module);
      execution.removed_globals = before - module.globals().size(); execution.changed = execution.changed_symbols != 0;
    } else if (name == "tailcallelim") {
      for (const auto& function : module.functions()) {
        execution.changed_loops += eliminateTailRecursion(*function); analyses.invalidate(*function, false);
      }
      execution.changed = execution.changed_loops != 0;
    } else if (name == "inline") {
      execution.rewritten_instructions = inlineSmallFunctions(module, module_analyses);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "ipsccp") {
      execution.rewritten_instructions = propagateInterproceduralConstants(module, analyses, module_analyses);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "function-attrs") {
      execution.changed_symbols = inferFunctionAttributes(module, module_analyses);
      execution.changed = execution.changed_symbols != 0;
    } else if (name == "basiccg") {
      module_analyses.callGraph();
    } else if (name == "reassociate") {
      for (const auto& function : module.functions()) execution.rewritten_instructions += reassociateExpressions(*function);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "gvn") {
      for (const auto& function : module.functions()) execution.removed_instructions += eliminateRedundantValues(*function, analyses);
      execution.changed = execution.removed_instructions != 0;
    } else if (name == "sccp") {
      for (const auto& function : module.functions())
        execution.rewritten_instructions += propagateSparseConstants(*function, analyses);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "simplifycfg") {
      for (const auto& function : module.functions()) execution.rewritten_instructions += simplifyCFG(*function, analyses);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "instcombine") {
      for (const auto& function : module.functions()) execution.rewritten_instructions += combineInstructions(*function);
      execution.changed = execution.rewritten_instructions != 0;
    } else if (name == "loop-unroll") {
      for (const auto& function : module.functions()) execution.changed_loops += unrollSmallLoops(*function, analyses);
      execution.changed = execution.changed_loops != 0;
    } else if (name == "indvars") {
      for (const auto& function : module.functions())
        execution.removed_instructions += simplifyInductionVariables(*function, analyses);
      execution.changed = execution.removed_instructions != 0;
    } else if (name == "licm") {
      for (const auto& function : module.functions())
        execution.hoisted_instructions += hoistLoopInvariants(*function, analyses);
      execution.changed = execution.hoisted_instructions != 0;
    } else if (name == "da") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.dependenceAnalysis(*function);
    } else if (name == "scalar-evolution") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.scalarEvolution(*function);
    } else if (name == "loop-rotate") {
      for (const auto& function : module.functions()) execution.changed_loops += rotateLoops(*function, analyses);
      execution.changed = execution.changed_loops != 0;
    } else if (name == "loop-simplify") {
      for (const auto& function : module.functions())
        execution.changed_loops += simplifyLoops(*function, analyses);
      execution.changed = execution.changed_loops != 0;
    } else if (name == "loops") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.loopInfo(*function);
    } else if (name == "postdomtree") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.postDominatorTree(*function);
    } else if (name == "sroa") {
      for (const auto& function : module.functions()) {
        execution.scalarized_allocas += scalarReplaceAggregates(*function).scalarized_allocas;
        analyses.invalidate(*function, true);
      }
      execution.changed = execution.scalarized_allocas != 0;
    } else if (name == "dse") {
      for (const auto& function : module.functions())
        execution.removed_instructions += eliminateDeadStores(*function, analyses);
      execution.changed = execution.removed_instructions != 0;
    } else if (name == "memdep") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.memoryDependence(*function);
    } else if (name == "basic-aa") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.basicAliasAnalysis(*function);
    } else if (name == "domtree") {
      for (const auto& function : module.functions())
        if (!function->isDeclaration()) analyses.dominatorTree(*function);
    } else if (name == "globaldce" || name == "strip-dead-prototypes") {
      analyses.clear();
      const auto globals_before = module.globals().size();
      execution.removed_functions = name == "globaldce" ? eliminateGlobalDeadCode(module)
                                                       : stripDeadPrototypes(module);
      execution.removed_globals = globals_before - module.globals().size();
      execution.changed = execution.removed_functions != 0 || execution.removed_globals != 0;
    } else if (name == "dce" || name == "adce") {
      for (const auto& function : module.functions())
        execution.removed_instructions += name == "dce" ? eliminateDeadCode(*function)
                                                       : eliminateAggressiveDeadCode(*function);
      execution.changed = execution.removed_instructions != 0;
    } else if (name == "mem2reg") {
      for (const auto& function : module.functions()) {
        const auto transformed = promoteMemoryToRegister(*function, analyses);
        execution.changed |= transformed.changed();
        execution.promoted_allocas += transformed.promoted_allocas;
        execution.inserted_phis += transformed.inserted_phis;
        analyses.invalidate(*function, true);
      }
    } else {
      throw std::logic_error("registered pass has no runner: " + name);
    }
    const auto pass_end = timed ? Clock::now() : Clock::time_point{};
    if (!verified_by_pass && verify_each_pass_)
      requireVerified(module, "invalid output after " + name);
    if (verify_each_pass_) result.output_verified = true;
    const auto verify_end = timed ? Clock::now() : Clock::time_point{};
    if (timed) {
      execution.milliseconds = elapsedMilliseconds(pass_start, pass_end);
      execution.verification_milliseconds = elapsedMilliseconds(pass_end, verify_end);
    }
    result.changed |= execution.changed;
    result.executions.push_back(std::move(execution));
  }
  return result;
}

} // namespace nvc::middle
