#pragma once
#include "nvc/lowering/Lowering.h"
#include <string>
#include <vector>

namespace nvc::lowering {
struct BackendArtifact { std::string llvm_ir, manifest, abi_declarations; };
// Pass selection is explicit. The implementation order is not an optimization
// level. Public exports are always preserved for an explicitly selected internalize.
diagnostics::Result<BackendArtifact> compile(const nova::ast::v1::TranslationUnit& input,
                                              const LoweringOptions& options,
                                              const std::vector<std::string>& passes = {});
} // namespace nvc::lowering
