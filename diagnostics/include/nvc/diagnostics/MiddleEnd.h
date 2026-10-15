#pragma once

// Optional adapter. Core Diagnostics.h has no IR or middle-end dependency.
#include "nvc/diagnostics/Diagnostics.h"
#include "nvc/ir/Verifier.h"
#include "nvc/middle/PassManager.h"

namespace nvc::diagnostics {
Diagnostic adaptVerification(const ir::VerificationDiagnostic& diagnostic,
                             const Registry& registry, const SourceManager& sources);
Result<void> verifyModule(const ir::Module& module, const Registry& registry,
                          const SourceManager& sources);
// Objects captured by reference must outlive run(). Exports are copied; an
// absent export set stays absent, including for internalize. No default entry.
void addMiddlePass(PipelineBuilder& pipeline, ir::Module& module, std::string name,
                   const Registry& registry, const SourceManager& sources,
                   std::optional<std::vector<std::string>> exports = std::nullopt);
} // namespace nvc::diagnostics
