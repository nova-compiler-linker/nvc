// Semantic analysis driver.
//
// Pipeline (see docs/architecture.md):
//   1. setup         package/module scopes, built-in interface modules (uni/math)
//   2. imports       resolve import declarations
//   3. declarations  resolve all pending types, register declarations, merge
//                    out-of-class member function definitions
//   4. classes       base classes, override validation, default constructors,
//                    initializer_self synthesis, hook signatures
//   5. constants     compile-time evaluation of package constants / static fields
//   6. bodies        expression type checking with conversion insertion,
//                    overload resolution, range/foreach normalization
//   7. flow checks   definite initialization, return paths, borrow lifetimes,
//                    async rules, main signature; function semantic summaries
//
// On success every expression carries ExprInfo and the module set is ready for
// contract emission. On failure diagnostics are reported and the caller must
// not emit a TranslationUnit.
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "nova/Ast/Ast.h"
#include "nova/Support/Diagnostic.h"

namespace nova {

struct SemaStats {
  std::size_t functions = 0;
  std::size_t classes = 0;
  std::size_t expressions = 0;
};

class Sema {
public:
  // uniFile/mathFile: pseudo source buffers registered by the frontend for
  // synthesized interface declarations (their spans must live somewhere valid).
  Sema(AstContext& ctx, const SourceManager& sm, DiagnosticEngine& diags,
       std::string packageName, FileIndex uniFile, FileIndex mathFile);

  // modules: user modules produced by the parser (one per source file).
  // parseOutputs: matching parser outputs (imports, pending method defs).
  void run(std::vector<ModuleInfo*>& modules, std::vector<ParseOutput*> parseOutputs);

  // All modules (user first, then synthesized interface modules).
  const std::vector<ModuleInfo*>& allModules() const { return allModules_; }
  const std::vector<ModuleInfo*>& primaryModules() const { return primaryModules_; }
  Scope* packageScope() const { return packageScope_; }
  TypePool& types() { return pool_; }
  const TypePool& types() const { return pool_; }
  const SemaStats& stats() const { return stats_; }

  // Marks whether any check failed; the frontend refuses to emit a contract
  // translation unit when this is true.
  bool hasErrors() const { return diags.hasErrors(); }

  // Exposed for argument-binding helpers implemented outside the class body.
  BorrowFact* exposeFactForPlace(Expr* place) { return factForPlace(place); }
  void reportShapeError(Expr* e, const std::string& msg);
  Scope* lifetimeOfPlacePublic(Expr* place);
  BorrowFact* exposeFactForPlacePublic(Expr* place);
  void classifyBorrowReturn(FuncDecl* fn, BorrowFact* fact, SourceRange span);
  static bool scopeWithinPublic(const Scope* inner, const Scope* outer) {
    return scopeWithin(inner, outer);
  }

private:
  // --- passes ---
  void setupModules(std::vector<ModuleInfo*>& modules);
  void createBuiltinModules();
  void processImports();
  void processDeclarations();
  void processClasses();
  void processConstants();
  void processBodies();
  void runFlowChecks();

  // --- module/package lookup ---
  ModuleInfo* findModule(const std::string& packageName, const std::string& moduleName) const;
  std::vector<Decl*> lookupPackageExport(const std::string& packageName, const std::string& name) const;

  // --- declarations ---
  bool resolveParsedType(const ParsedType& pt, const Type** out, BindingMode* binding,
                         bool* objectReadonly, bool paramContext, SourceRange span);
  const Type* resolveTypeExpr(const ParsedType& pt, bool paramContext);
  void declareTopLevel(ModuleInfo* module);
  void declareClassMembers(ClassDecl* klass);
  void checkModuleNameClashes(ModuleInfo* module);
  void resolveFunctionSignature(FuncDecl* fn, ModuleInfo* module);
  void resolveLocalSignature(VarDecl* var, SourceRange span);
  void mergeMethodDefinitions();

  // --- classes ---
  void resolveBaseClasses();
  bool classDerivesFrom(ClassDecl* klass, ClassDecl* base) const;
  void validateOverrides(ClassDecl* klass);
  void ensureDefaultConstructor(ClassDecl* klass);
  void ensureInitializerSelf(ClassDecl* klass);
  void checkConstructorSuperCalls(ClassDecl* klass);
  void checkHookSignatures(ClassDecl* klass);
  std::vector<FuncDecl*> collectMethods(ClassDecl* klass, bool includeStatic) const;
  FuncDecl* findNoArgConstructor(ClassDecl* klass);

  // --- bodies ---
  void checkFunctionBody(FuncDecl* fn);
  void checkFieldInitializers(ClassDecl* klass);
  Expr* checkExpr(Expr* e, bool valueContext);
  Expr* checkExprWithTarget(Expr* e, const Type* targetType, bool valueContext);
  Expr* checkLvalue(Expr* e); // validates and returns rewritten target
  Expr* derefToValue(Expr* e);
  Expr* checkCallSite(CallSite* call, bool valueContext);
  Expr* checkName(Name* name, bool valueContext);
  Expr* checkField(Field* field, bool valueContext);
  Expr* checkIndex(Index* index, bool valueContext);
  Expr* checkStringSlice(StringSlice* slice, bool valueContext);
  Expr* checkArrayLiteral(ArrayLit* lit, const Type* target);
  Expr* checkBinary(Binary* b, bool valueContext);
  Expr* checkUnary(Unary* u, bool valueContext);
  Expr* checkExplicitConversion(CallSite* call, const std::string& typeKeyword);
  Expr* checkBlockExpr(Block* b, bool valueContext);
  Expr* checkIfExpr(If* e, bool valueContext);
  Expr* checkMatchExpr(Match* m, bool valueContext);
  Expr* checkAwait(Await* a, bool valueContext);

  // --- statements ---
  void checkStmtList(const std::vector<Stmt*>& stmts, Scope* blockScope);
  Stmt* checkStmt(Stmt* s);
  void checkDeclStmt(DeclStmt* s);
  Stmt* checkForStmt(ForEachStmt* s);
  void checkLoopBody(Block* body, Stmt* loop);
  void checkReturn(ReturnStmt* r);
  void computeBlockCompletion(Block* b);
  Completion stmtCompletion(const Stmt* s);
  bool warnDeadCode(const Stmt* s);
  void note2(Severity sev, const char* code, std::string msg, SourceRange r);
  bool noneAllowed_ = false; // 'none' literal position tracking (S-48)

  // Flow-sensitive analysis engine (defined in SemaCheck.cpp).
  class FlowVisitor;
  friend class FlowVisitor;

  // --- overload resolution ---
  struct Candidate {
    FuncDecl* fn = nullptr;
    int promotions = 0;
    int upcasts = 0;
    bool exact = false;
    bool bindable = false;
  };
  FuncDecl* resolveOverload(const std::string& name, const std::vector<FuncDecl*>& group,
                            const std::vector<Expr*>& args, SourceRange span,
                            Expr* receiver, std::vector<CallArg>* outArgs);
  int conversionCost(const Type* from, const Type* to, bool* exact, bool* upcast) const;

  // --- scopes & names ---
  struct ResolvedName {
    enum Kind { NotFound, Var, FuncGroup, ClassT, AliasT, ModuleT };
    Kind kind = NotFound;
    VarDecl* var = nullptr;
    std::vector<FuncDecl*> funcs;
    ClassDecl* klass = nullptr;
    TypeAliasDecl* alias = nullptr;
    ModuleInfo* module = nullptr;
  };
  Scope* makeScope(ScopeKind kind, Scope* parent, ModuleInfo* module);
  ResolvedName resolveNameExpr(const std::vector<std::string>& parts, SourceRange span);
  std::vector<Decl*> lookupBare(const std::string& name) const; // full resolution chain
  std::vector<Decl*> lookupInModule(ModuleInfo* module, const std::string& name) const;
  Decl* resolveQualifiedName(const std::vector<std::string>& parts, SourceRange span);
  static bool scopeWithin(const Scope* inner, const Scope* outer);
  bool inClassContext() const { return curClass_ != nullptr; }
  bool canAccessMember(Visibility vis, ClassDecl* memberClass) const;
  FuncDecl* resolveMethodCall(ClassDecl* staticType, const std::string& name,
                              SourceRange span, bool* isPrivateCall);
  std::vector<FuncDecl*> collectMethodGroup(ClassDecl* staticType, const std::string& name) const;
  FuncDecl* makeSyntheticBuiltin(const std::string& name, BuiltinOp op);
  FuncDecl* makeStringLengthBuiltin();
  FuncDecl* makeArrayLengthBuiltin();
  FuncDecl* makeFormatBuiltin();
  FuncDecl* stringLengthBuiltin_ = nullptr;
  FuncDecl* arrayLengthBuiltin_ = nullptr;
  FuncDecl* formatBuiltin_ = nullptr;

  CallArg makeCallArg(Expr* arg, VarDecl* param, Scope* callScope);
  Call* checkBuiltinCall(CallSite* call, FuncDecl* builtin);
  Expr* checkConstruct(ClassDecl* klass, CallSite* call);
  void finishCallInfo(Call* c, FuncDecl* target);

  // --- borrow facts ---
  BorrowFact* makeFact(BorrowOrigin origin, VarDecl* root, Expr* owner, Scope* region,
                       std::vector<BorrowFact*> deps = {});
  BorrowFact* factForPlace(Expr* place);
  Scope* lifetimeOfPlace(Expr* place);
  bool isStablePlace(Expr* place);

  // --- flow checks ---
  void checkDefiniteInit(FuncDecl* fn);
  void checkBorrowLifetimes(FuncDecl* fn);
  void checkAliasBindingLifetimes(Block* b);
  void checkBorrowReturns(FuncDecl* fn, Block* b);
  void checkReturnPaths(FuncDecl* fn);
  void finalizeSummary(FuncDecl* fn);
  void finalizeSummaries();
  void checkMain();
  void checkReservedNames();

  // --- constants ---
  struct ConstValue {
    bool valid = false;
    bool isInt = false;
    std::int64_t i = 0;
    double f = 0.0;
    bool b = false;
    std::uint8_t c = 0;
  };
  bool constEval(Expr* e, ConstValue* out);

  // --- misc helpers ---
  Expr* insertConversion(Expr* e, const Type* to, ConversionOrigin origin);
  const Type* commonNumericType(const Type* a, const Type* b) const;
  Expr* wrapRead(Expr* place);
  Expr* makeIntLiteral(std::int32_t v, SourceRange span, bool synthesized = true);
  void note(Severity sev, const char* code, std::string msg, SourceRange r);
  void error(const char* code, std::string msg, SourceRange r,
             std::vector<Diagnostic> notes = {});

public:
  // Accessed by the emitter / flow passes.
  AstContext& ctx;
  DiagnosticEngine& diags;

private:
  std::string packageName_;
  const SourceManager& sm_;
  FileIndex uniFile_;
  FileIndex mathFile_;
  TypePool pool_;
  BuiltinTypes bty_;
  Scope* packageScope_ = nullptr;
  ModuleInfo* uniModule_ = nullptr;
  ModuleInfo* mathModule_ = nullptr;
  FuncDecl* uniPrint_ = nullptr;
  FuncDecl* uniPrintln_ = nullptr;
  FuncDecl* uniInput_ = nullptr;
  FuncDecl* uniExit_ = nullptr;
  FuncDecl* uniInputInt_ = nullptr;
  FuncDecl* uniInputFloat_ = nullptr;
  std::vector<ModuleInfo*> allModules_;
  std::vector<ModuleInfo*> primaryModules_;
  std::vector<ModuleInfo*> userModules_;
  std::vector<ParseOutput*> parseOutputs_;

  // current checking context
  FuncDecl* curFunc_ = nullptr;
  ClassDecl* curClass_ = nullptr;
  Scope* curScope_ = nullptr;          // innermost lexical scope during body checks
  Scope* curTaskOwnerScope_ = nullptr; // innermost Block scope (async task owner)
  std::vector<Stmt*> loopStack_;
  ModuleInfo* curModule_ = nullptr;

  // call sites awaiting effect patching once summaries exist
  std::vector<Call*> recordedCalls_;

  // out-of-class definitions awaiting merge
  std::vector<std::pair<ClassDecl*, FuncDecl*>> pendingMethodDefs_;

  // functions with bodies already checked (dedup for merged definitions)
  std::unordered_map<FuncDecl*, bool> checkedFunctions_;

  SemaStats stats_;
};

} // namespace nova
