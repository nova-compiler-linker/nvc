// Contract emitter: translates the frontend's annotated AST into the
// nova::ast::v1::TranslationUnit defined by the AST handoff contract
// (《Nova-AST交接契约-单文件版.md》 v1.0, §19).
//
// Guarantees:
//  * Table IDs are 1-based; 0 is never emitted (契约 §2.2).
//  * NodeIds are unique across declarations, expressions and statements.
//  * Types are interned in first-use order; ClassTypes reference the class
//    declaration's DeclId.
//  * The output is only produced when semantic analysis succeeded; partial
//    units are never emitted (契约 §1.2).
#pragma once

#include "nova/Contract/NovaAST.h"
#include "nova/Sema/Sema.h"
#include "nova/Support/SourceManager.h"

namespace nova {

struct EmitterOptions {
  // Semantic baseline string recorded in the TranslationUnit (契约 §2.4).
  std::string semanticBaseline = "nova-spec-merged-2.0-2026-10-15";
};

class ContractEmitter {
public:
  ContractEmitter(const SourceManager& sm, Sema& sema, EmitterOptions options = {});

  bool emit(nova::ast::v1::TranslationUnit& out);

private:
  const SourceManager& sm_;
  Sema& sema_;
  EmitterOptions opts_;

  nova::ast::v1::TranslationUnit* out_ = nullptr;

  // ID assignment (1-based; index maps stored 0-based).
  std::uint32_t nextNodeId_ = 1;
  std::unordered_map<const void*, std::uint32_t> scopeIds_;
  std::unordered_map<const Decl*, std::uint32_t> declIds_;
  std::unordered_map<const Expr*, std::uint32_t> exprIds_;
  std::unordered_map<const Stmt*, std::uint32_t> stmtIds_;
  std::unordered_map<const BorrowFact*, std::uint32_t> borrowIds_;
  std::unordered_map<const Type*, std::uint32_t> typeIds_;
  bool emissionFailed_ = false;

  // usage tracking for pending decisions
  bool usedArrayParamShape_ = false;
  bool usedViewAcrossCall_ = false;
  bool usedAsyncCallBorrowTemp_ = false;
  SourceRange firstArrayParamSpan_;
  SourceRange firstViewCallSpan_;
  SourceRange firstAsyncTempSpan_;
  const Decl* firstArrayParamDecl_ = nullptr;

 public:
  // Issue-scanning hooks (implemented in Emitter.cpp / EmitterWalk.cpp).
  void markViewAcrossCall(SourceRange r);
  void markAsyncTempBorrow(SourceRange r);

 private:

  // --- ID assignment ---
  std::uint32_t scopeId(Scope* s);
  std::uint32_t typeId(const Type* t);
  std::uint32_t borrowId(BorrowFact* f);
  std::uint32_t declId(const Decl* d);

  void collectDeclarations();
  void collectDecl(Decl* d);
  void collectFunction(FuncDecl* fn);
  void collectClass(ClassDecl* klass);
  void collectBlockDecls(Block* b);
  void collectStmtDecls(Stmt* s);
  void collectExprDecls(Expr* e);

  // --- emission ---
  std::uint32_t emitDecl(Decl* d);
  std::uint32_t emitExpr(Expr* e);
  std::uint32_t emitStmt(Stmt* s);
  void fillDeclarations();
  void fillDeclTree(Decl* d);
  void fillBlockTree(Block* b);
  void fillStmtTree(Stmt* s);
  void fillExprTree(Expr* e);
  void fillOne(Decl* d);
  void emitSummary(FuncDecl* fn);

  nova::ast::v1::NodeHeader header(const SourceRange& span, bool synthesized);
  nova::ast::v1::SourceSpan mapSpan(const SourceRange& span);

  void scanForPendingDecisions();
  void registerPendingDecisions();
  void scanFnIssues(FuncDecl* fn);
  void scanStmtIssues(Stmt* s, bool inAsync);
  void scanExprIssues(Expr* e, bool inAsync);

  // enum mappings
  static nova::ast::v1::BindingMode mapBinding(BindingMode m);
  static nova::ast::v1::ResultMode mapResult(ResultMode m);
  static nova::ast::v1::Visibility mapVisibility(Visibility v);
  static nova::ast::v1::Storage mapStorage(Storage s);
  static nova::ast::v1::ParameterRole mapParamRole(ParameterRole r);
  static nova::ast::v1::ExecutionKind mapExecution(ExecutionKind e);
  static nova::ast::v1::Linkage mapLinkage(Linkage l);
  static nova::ast::v1::BuiltinOperation mapBuiltin(BuiltinOp b);
  static nova::ast::v1::DispatchKind mapDispatch(DispatchKind d);
  static nova::ast::v1::ParameterEffectKind mapEffect(ParameterEffectKind e);
  static nova::ast::v1::Category mapCategory(Category c);
  static nova::ast::v1::BorrowOriginKind mapBorrowOrigin(BorrowOrigin o);
  static nova::ast::v1::LifetimeCheck mapLifetimeCheck(LifetimeCheck c);
  static nova::ast::v1::IterableKind mapIterable(IterableKind k);
};

// Human-readable dump of a contract TranslationUnit for debugging/inspection.
void dumpTranslationUnit(const nova::ast::v1::TranslationUnit& tu, std::string& out);

} // namespace nova
