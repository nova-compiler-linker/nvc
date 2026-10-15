#pragma once

#include "nvc/ir/IR.h"

#include <string>
#include <vector>

namespace nvc::ir {

enum class VerificationCode {
  EmptyDefinition, MissingTerminator, TerminatorPosition, OperandShape,
  TypeMismatch, ForeignValue, InvalidPhi, NotDominated, UseDefMismatch, EntryPredecessor
};

struct VerificationDiagnostic {
  VerificationCode code;
  std::string message;
  const Function* function = nullptr;
  const BasicBlock* block = nullptr;
  const Instruction* instruction = nullptr;
};

// Diagnostics reference Module-owned objects; consume before mutating/destroying it.
std::vector<VerificationDiagnostic> verify(const Module& module);

} // namespace nvc::ir
