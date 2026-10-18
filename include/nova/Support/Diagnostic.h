// Diagnostic engine for the Nova frontend.
//
// Every diagnostic carries a stable machine-readable code (NOVA-E-*, NOVA-W-*)
// and a source range, per 规范 §13.4. The minimal mandatory code set is listed
// in 规范附录 D; the complete catalogue lives in docs/diagnostics.md.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nova/Support/SourceManager.h"

namespace nova {

enum class Severity {
  Note,
  Warning,
  Error,
  Fatal, // aborts compilation immediately after reporting
};

struct Diagnostic {
  Severity severity;
  std::string code;    // e.g. "NOVA-E-TYPE"; empty for ad-hoc notes
  std::string message;
  SourceRange range;   // may be invalid for file-less notes
  std::vector<Diagnostic> notes; // attached sub-diagnostics
};

// Codes are grouped in the header so producers can share them. The list below
// is the frontend's complete output surface; see docs/diagnostics.md for the
// rationale and the mapping to the spec clauses.
namespace diag {
// Name binding & scopes
inline constexpr const char* UndeclaredName = "NOVA-E-UNDECLARED";
inline constexpr const char* AmbiguousName = "NOVA-E-AMBIGUOUS";
inline constexpr const char* Redefinition = "NOVA-E-REDEFINITION";
inline constexpr const char* NotAType = "NOVA-E-NOT-A-TYPE";
inline constexpr const char* NotAValue = "NOVA-E-NOT-A-VALUE";
inline constexpr const char* AccessDenied = "NOVA-E-ACCESS";
inline constexpr const char* ForwardRef = "NOVA-E-FORWARD-REF";
// Types & conversions
inline constexpr const char* TypeMismatch = "NOVA-E-TYPE";
inline constexpr const char* VoidInValueContext = "NOVA-E-VOID-VALUE";
inline constexpr const char* NoConversion = "NOVA-E-CONVERSION";
inline constexpr const char* BranchTypeMismatch = "NOVA-E-BRANCH-TYPE";
// Lvalues, references & lifetimes
inline constexpr const char* NotLvalue = "NOVA-E-NOT-LVALUE";
inline constexpr const char* NotWritable = "NOVA-E-NOT-WRITABLE";
inline constexpr const char* BorrowLifetime = "NOVA-E-BORROW-LIFETIME";
inline constexpr const char* BorrowMode = "NOVA-E-BORROW-MODE";
// Initialization
inline constexpr const char* UseBeforeInit = "NOVA-E-USE-BEFORE-INIT";
inline constexpr const char* MissingInit = "NOVA-E-MISSING-INIT";
// Control flow
inline constexpr const char* MissingReturn = "NOVA-E-RETURN";
inline constexpr const char* BadJumpTarget = "NOVA-E-JUMP";
// Overloads & calls
inline constexpr const char* OverloadNoMatch = "NOVA-E-OVERLOAD";
inline constexpr const char* CallArity = "NOVA-E-ARITY";
// Literals & constants
inline constexpr const char* IntLiteralRange = "NOVA-E-INT-LITERAL";
inline constexpr const char* NotConstant = "NOVA-E-NOT-CONSTANT";
inline constexpr const char* BadLiteral = "NOVA-E-LITERAL";
// Arrays, strings, classes
inline constexpr const char* ArrayShape = "NOVA-E-ARRAY-SHAPE";
inline constexpr const char* ArrayElemType = "NOVA-E-ARRAY-ELEM";
inline constexpr const char* ClassMember = "NOVA-E-CLASS-MEMBER";
inline constexpr const char* OverrideMismatch = "NOVA-E-OVERRIDE";
inline constexpr const char* CtorRule = "NOVA-E-CTOR";
inline constexpr const char* Inheritance = "NOVA-E-INHERIT";
// Async
inline constexpr const char* AsyncRule = "NOVA-E-ASYNC";
inline constexpr const char* YieldRule = "NOVA-E-YIELD";
// Program structure
inline constexpr const char* Syntax = "NOVA-E-SYNTAX";
inline constexpr const char* Lexical = "NOVA-E-LEX";
inline constexpr const char* MainSignature = "NOVA-E-MAIN";
inline constexpr const char* ImportResolve = "NOVA-E-IMPORT";
inline constexpr const char* NoneMisplaced = "NOVA-E-NONE-PLACE";
// Warnings
inline constexpr const char* FloatPrecision = "NOVA-W-FLOAT-PRECISION";
inline constexpr const char* FloatOverflow = "NOVA-W-FLOAT-OVERFLOW";
inline constexpr const char* DeadCode = "NOVA-W-DEAD-CODE";
inline constexpr const char* Precedence = "NOVA-W-PRECEDENCE";
} // namespace diag

class DiagnosticEngine {
public:
  explicit DiagnosticEngine(const SourceManager& sm) : sm_(sm) {}

  void report(Severity sev, const char* code, std::string message, SourceRange range);
  void report(Severity sev, const char* code, std::string message, SourceRange range,
              std::vector<Diagnostic> notes);

  // Formatted rendering: "path:line:col: severity[code]: message".
  std::string render(const Diagnostic& d) const;
  void renderAll(std::string& out) const;

  bool hasErrors() const;
  const std::vector<Diagnostic>& diagnostics() const { return diags_; }
  void clear() { diags_.clear(); }

  const SourceManager& sourceManager() const { return sm_; }

private:
  const SourceManager& sm_;
  std::vector<Diagnostic> diags_;
};

} // namespace nova
