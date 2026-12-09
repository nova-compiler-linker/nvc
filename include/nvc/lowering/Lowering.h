#pragma once

#include "nvc/diagnostics/Diagnostics.h"
#include "nvc/ir/IR.h"
#include "nvc/lowering/TypedAST.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nvc::lowering {
inline constexpr const char* backendDataLayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128";
inline constexpr const char* semanticBaseline = "nova-2.0-2026-10-15";
// The frontend's existing identifier names the exact same dated specification.
inline constexpr const char* frontendSemanticBaseline = "nova-spec-merged-2.0-2026-10-15";

// The concrete ABI bridge is explicit and versioned. The fifth-chapter trap
// symbol is adopted, but its conflicting inline string layout is not.
struct RuntimeABI {
  std::string version = "nova-runtime-v1";
  std::string managed_prefix = "__nova_rt_v1_";
  std::string trap_symbol = "__nova_trap";
  std::string exit_symbol = "__nova_exit";
  std::int32_t bounds_code = 2001, arithmetic_code = 2002, conversion_code = 2005, zero_step_code = 2005;
};
struct AbiRecordOptions {
  std::string package_origin, package_version;
  std::string minimum_os = "4.19", minimum_libc = "2.36", runtime_minimum = "1.0.0";
};
struct LoweringOptions {
  ir::TargetDescription target; // required, never inferred from the host
  RuntimeABI runtime;
  // Explicit choice for the contract P03: mathematical range induction uses i64,
  // never exposing out-of-i32 terminal values or inventing an extra trap.
  bool wide_range_induction = true;
  std::optional<AbiRecordOptions> abi_record;
  bool emit_entrypoint = false; // exactly one primary Nova main(), else library
  // Debug aid: verify the whole module after every middle-end pass. The final
  // delivery verification always runs. Off by default for compile throughput.
  bool verify_each_pass = false;
  // Debug aid: verify the module at the end of lowering. The delivery path
  // verifies again after the pass pipeline, so production can skip this copy.
  bool verify_lowering_output = true;
  // Explicit native/exported symbol overrides keyed by one-based DeclId.
  // ImportedNative declarations require this map; no guessed native ABI name.
  std::map<std::uint32_t, std::string> symbols;
};
struct RuntimeRequirement {
  std::string symbol, signature, semantic_contract;
};
struct Export {
  std::uint32_t declaration;
  std::string symbol, signature;
};
struct FieldLayout { std::uint32_t declaration; std::size_t offset; std::string name, type; };
struct MethodLayout { std::uint32_t declaration; std::size_t slot; std::string symbol, name, signature; };
struct ClassMetadata {
  std::uint32_t declaration;
  std::string name;
  std::size_t size, alignment;
  std::vector<FieldLayout> fields;
  std::vector<MethodLayout> methods;
};
struct AbiUse {
  std::uint32_t declaration = 0;
  std::string operation, member;
  std::optional<std::size_t> slot;
  nova::ast::v1::SourceSpan source{};
};
struct LoweredModule {
  // Destruction order matters: module first, then its Context.
  std::unique_ptr<ir::Context> context;
  std::unique_ptr<ir::Module> module;
  std::string runtime_abi;
  std::vector<RuntimeRequirement> requirements;
  std::vector<Export> exports;
  std::vector<Export> imports;
  std::vector<ClassMetadata> classes;
  std::vector<AbiUse> abi_uses;
};

// Validates the read-only Typed AST before producing owned IR. Failure never
// exposes a partially lowered module. No LLVM library or backend is linked.
diagnostics::Result<LoweredModule> lower(const nova::ast::v1::TranslationUnit& unit,
                                         const LoweringOptions& options);
// Delivery checks target configuration, verifies IR (unless the caller just
// verified it), and emits LLVM-18 text. This is also the bridge for modules
// constructed by existing middle-end users.
diagnostics::Result<std::string> emitBackendIR(const ir::Module& module, bool verify_first = true);
std::string emitBackendManifest(const LoweredModule& module);
// Uses already-rendered IR text for the fingerprint when provided; otherwise
// renders and verifies the module again.
std::string emitBackendManifest(const LoweredModule& module, const std::string* ir_text);
diagnostics::Result<std::string> emitAbiDeclarations(const nova::ast::v1::TranslationUnit& unit,
    const LoweredModule& module, const AbiRecordOptions& options);

} // namespace nvc::lowering
