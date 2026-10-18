// Frontend driver: orchestrates lexing, parsing, semantic analysis and
// contract emission for a set of Nova source files (one module per file).
//
// Typical middle-end integration (see docs/frontend/contract-status.md):
//
//   nova::FrontendOptions opts;
//   opts.inputFiles = {"main.nova", "util.nova"};
//   nova::FrontendResult result = nova::compileFrontend(opts);
//   if (result.success) {
//     lower(*result.translationUnit, loweringOptions);  // 中端入口
//   } else {
//     render(result.diagnostics);                      // NOVA-E-* 输出
//   }
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "nova/Contract/NovaAST.h"
#include "nova/Support/Diagnostic.h"

namespace nova {

struct FrontendOptions {
  // Input files, one Nova module each; module name = basename without ".nova".
  std::vector<std::string> inputFiles;

  // Package identity (logical name, not a filesystem path — 契约 §5.5).
  std::string packageName = "main";

  // Semantic baseline recorded in the TranslationUnit (契约 §2.4).
  std::string semanticBaseline = "nova-spec-merged-2.0-2026-10-15";
};

struct FrontendResult {
  // True iff semantic analysis succeeded and a TranslationUnit was produced.
  bool success = false;

  // Valid only when success == true; owned by the result.
  std::optional<nova::ast::v1::TranslationUnit> translationUnit;

  // All diagnostics in report order (errors imply success == false).
  std::vector<Diagnostic> diagnostics;

  // The same diagnostics pre-rendered as "file:line:col: severity[code]: msg".
  std::vector<std::string> renderedDiagnostics;
};

// Runs the full frontend pipeline. Never throws; all failures surface as
// diagnostics with success == false.
FrontendResult compileFrontend(const FrontendOptions& options);

// In-memory variant used by tests and tools: modules are (displayPath, content)
// pairs; module names derive from the display paths exactly like compileFrontend.
FrontendResult compileFrontendFromMemory(
    const std::vector<std::pair<std::string, std::string>>& modules,
    const std::string& packageName);

} // namespace nova
