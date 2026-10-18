#include "nova/Lower/Emitter.h"

#include <cassert>

namespace nova {

namespace cu = nova::ast::v1;

ContractEmitter::ContractEmitter(const SourceManager& sm, Sema& sema, EmitterOptions options)
    : sm_(sm), sema_(sema), opts_(std::move(options)) {}

std::uint32_t ContractEmitter::declId(const Decl* d) {
  if (!d) {
    emissionFailed_ = true;
    return 0;
  }
  auto it = declIds_.find(d);
  if (it == declIds_.end()) {
    emissionFailed_ = true;
    return 0;
  }
  return it->second;
}

cu::SourceSpan ContractEmitter::mapSpan(const SourceRange& span) {
  cu::SourceSpan out;
  out.file = cu::FileId{span.file + 1};
  out.begin = span.begin;
  out.end = span.end;
  return out;
}

cu::NodeHeader ContractEmitter::header(const SourceRange& span, bool synthesized) {
  cu::NodeHeader h;
  h.id = cu::NodeId{nextNodeId_++};
  h.span = mapSpan(span);
  h.origin = synthesized ? cu::SourceOrigin::Synthesized : cu::SourceOrigin::Written;
  return h;
}

std::uint32_t ContractEmitter::scopeId(Scope* s) {
  if (!s) return 1; // package scope fallback
  auto it = scopeIds_.find(s);
  if (it != scopeIds_.end()) return it->second;
  // Parents are always created before children; assign parent first.
  if (s->parent) scopeId(s->parent);
  std::uint32_t id = static_cast<std::uint32_t>(out_->scopes.size()) + 1;
  cu::Scope rec;
  switch (s->kind) {
    case ScopeKind::Package: rec.kind = cu::ScopeKind::Package; break;
    case ScopeKind::Module: rec.kind = cu::ScopeKind::Module; break;
    case ScopeKind::Function: rec.kind = cu::ScopeKind::Function; break;
    case ScopeKind::Block: rec.kind = cu::ScopeKind::Block; break;
    case ScopeKind::Iteration: rec.kind = cu::ScopeKind::Iteration; break;
    case ScopeKind::FullExpression: rec.kind = cu::ScopeKind::FullExpression; break;
  }
  if (s->parent) rec.parent = cu::ScopeId{scopeIds_[s->parent]};
  rec.module = cu::ModuleId{1}; // patched after the module table is built
  out_->scopes.push_back(rec);
  scopeIds_[s] = id;
  return id;
}

std::uint32_t ContractEmitter::typeId(const Type* t) {
  if (!t) {
    emissionFailed_ = true;
    return 0;
  }
  auto it = typeIds_.find(t);
  if (it != typeIds_.end()) return it->second;
  cu::Type rec;
  switch (t->kind) {
    case TypeKind::Builtin: {
      cu::BuiltinType b{cu::BuiltinKind::Void};
      switch (t->builtin) {
        case BuiltinKind::Void: b.kind = cu::BuiltinKind::Void; break;
        case BuiltinKind::Bool: b.kind = cu::BuiltinKind::Bool; break;
        case BuiltinKind::Char: b.kind = cu::BuiltinKind::Char; break;
        case BuiltinKind::Int: b.kind = cu::BuiltinKind::Int; break;
        case BuiltinKind::Float: b.kind = cu::BuiltinKind::Float; break;
        case BuiltinKind::String: b.kind = cu::BuiltinKind::String; break;
      }
      rec = b;
      break;
    }
    case TypeKind::Class: {
      cu::ClassType c;
      c.declaration = cu::DeclId{declId(static_cast<const Decl*>(t->classDecl->decl))};
      rec = c;
      break;
    }
    case TypeKind::FixedArray: {
      cu::FixedArrayType a;
      a.element = cu::TypeId{typeId(t->fixedElem)};
      a.dimensions = t->dims;
      rec = a;
      break;
    }
    case TypeKind::ArrayParam: {
      cu::ArrayParameterType a;
      if (t->paramElem) a.element = cu::TypeId{typeId(t->paramElem)};
      rec = a;
      break;
    }
    case TypeKind::Task: {
      cu::TaskType tt;
      tt.function = cu::DeclId{declId(static_cast<const Decl*>(t->taskFn->decl))};
      tt.result = cu::TypeId{typeId(t->taskResult)};
      rec = tt;
      break;
    }
    case TypeKind::Stream: {
      cu::StreamType st;
      st.function = cu::DeclId{declId(static_cast<const Decl*>(t->streamFn->decl))};
      st.element = cu::TypeId{typeId(t->streamElem)};
      rec = st;
      break;
    }
  }
  std::uint32_t id = static_cast<std::uint32_t>(out_->types.size()) + 1;
  out_->types.push_back(std::move(rec));
  typeIds_[t] = id;
  return id;
}

std::uint32_t ContractEmitter::borrowId(BorrowFact* f) {
  if (!f) return 0;
  auto it = borrowIds_.find(f);
  if (it != borrowIds_.end()) return it->second;
  std::uint32_t id = static_cast<std::uint32_t>(out_->borrows.size()) + 1;
  cu::BorrowFact rec;
  rec.origin = mapBorrowOrigin(f->origin);
  if (f->rootDecl) rec.root_declaration = cu::DeclId{declId(f->rootDecl->decl)};
  if (f->ownerValue) rec.owner_value = cu::ExprId{emitExpr(f->ownerValue)};
  rec.use_region = cu::ScopeId{scopeId(f->useRegion)};
  for (BorrowFact* dep : f->dependencies) {
    rec.dependencies.push_back(cu::BorrowId{borrowId(dep)});
  }
  rec.lifetime_check = mapLifetimeCheck(f->check);
  out_->borrows.push_back(rec);
  borrowIds_[f] = id;
  return id;
}

// ---------------------------------------------------------------------------
// Phase A: assign DeclIds before expressions so types, synthesized super
// calls and cross-class references can point at later declarations.
// ---------------------------------------------------------------------------

void ContractEmitter::collectDeclarations() {
  for (ModuleInfo* module : sema_.allModules()) {
    for (Decl* d : module->decls) {
      collectDecl(d);
    }
  }
}

void ContractEmitter::collectDecl(Decl* d) {
  if (!d || declIds_.count(d)) return;
  std::uint32_t id = static_cast<std::uint32_t>(out_->declarations.size()) + 1;
  out_->declarations.emplace_back(); // placeholder, filled in phase C
  declIds_[d] = id;

  switch (d->kind) {
    case Decl::Kind::Var:
      if (d->var && d->var->initializer) collectExprDecls(d->var->initializer);
      break;
    case Decl::Kind::Func:
      collectFunction(d->func);
      break;
    case Decl::Kind::Class:
      collectClass(d->klass);
      break;
    case Decl::Kind::TypeAlias:
      break;
  }
}

void ContractEmitter::collectFunction(FuncDecl* fn) {
  if (!fn) return;
  for (VarDecl* p : fn->params) collectDecl(p->decl);
  if (fn->selfParam) collectDecl(fn->selfParam->decl);
  if (fn->body) collectBlockDecls(fn->body);
}

void ContractEmitter::collectClass(ClassDecl* klass) {
  if (!klass) return;
  if (klass->initializerSelf) collectDecl(klass->initializerSelf->decl);
  for (Decl* m : klass->members) collectDecl(m);
  if (klass->synthesizedCtor) collectDecl(klass->synthesizedCtor->decl);
}

void ContractEmitter::collectBlockDecls(Block* b) {
  if (!b) return;
  for (Stmt* s : b->statements) collectStmtDecls(s);
  if (b->tail) collectExprDecls(b->tail);
}

void ContractEmitter::collectStmtDecls(Stmt* s) {
  if (!s) return;
  switch (s->kind) {
    case StmtKind::DeclStmt:
      collectDecl(static_cast<DeclStmt*>(s)->decl);
      break;
    case StmtKind::ExprStmt:
      collectExprDecls(static_cast<ExprStmt*>(s)->expr);
      break;
    case StmtKind::While: {
      WhileStmt* w = static_cast<WhileStmt*>(s);
      collectExprDecls(w->condition);
      collectBlockDecls(w->body);
      break;
    }
    case StmtKind::ForRange: {
      ForRangeStmt* f = static_cast<ForRangeStmt*>(s);
      collectDecl(f->variable->decl);
      collectExprDecls(f->start);
      collectExprDecls(f->stop);
      collectExprDecls(f->step);
      collectBlockDecls(f->body);
      break;
    }
    case StmtKind::ForEach: {
      ForEachStmt* f = static_cast<ForEachStmt*>(s);
      collectDecl(f->variable->decl);
      collectExprDecls(f->iterable);
      collectBlockDecls(f->body);
      break;
    }
    case StmtKind::Return:
      collectExprDecls(static_cast<ReturnStmt*>(s)->value);
      break;
    case StmtKind::Yield:
      collectExprDecls(static_cast<YieldStmt*>(s)->value);
      break;
    default:
      break;
  }
}

void ContractEmitter::collectExprDecls(Expr* e) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::ArrayLit: {
      for (Expr* element : static_cast<ArrayLit*>(e)->elements) collectExprDecls(element);
      break;
    }
    case ExprKind::Read:
      collectExprDecls(static_cast<Read*>(e)->place);
      break;
    case ExprKind::Unary:
      collectExprDecls(static_cast<Unary*>(e)->operand);
      break;
    case ExprKind::Binary: {
      Binary* b = static_cast<Binary*>(e);
      collectExprDecls(b->lhs);
      collectExprDecls(b->rhs);
      break;
    }
    case ExprKind::Convert:
      collectExprDecls(static_cast<Convert*>(e)->operand);
      break;
    case ExprKind::MaterializeTemp:
      collectExprDecls(static_cast<MaterializeTemp*>(e)->value);
      break;
    case ExprKind::BindRef:
      collectExprDecls(static_cast<BindRef*>(e)->place);
      break;
    case ExprKind::Assign: {
      Assign* a = static_cast<Assign*>(e);
      collectExprDecls(a->target);
      collectExprDecls(a->value);
      break;
    }
    case ExprKind::MultiAssign: {
      MultiAssign* a = static_cast<MultiAssign*>(e);
      for (Expr* target : a->targets) collectExprDecls(target);
      for (Expr* value : a->values) collectExprDecls(value);
      break;
    }
    case ExprKind::Block: collectBlockDecls(static_cast<Block*>(e)); break;
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      collectExprDecls(i->condition);
      collectBlockDecls(i->thenBlock);
      collectExprDecls(i->elseBranch);
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      collectExprDecls(m->subject);
      for (MatchArm& arm : m->arms) {
        collectExprDecls(arm.pattern);
        collectBlockDecls(arm.body);
      }
      collectExprDecls(m->elseBlock);
      break;
    }
    case ExprKind::Call: {
      Call* c = static_cast<Call*>(e);
      if (c->receiver) collectExprDecls(c->receiver);
      for (const CallArg& ca : c->args) collectExprDecls(ca.expression);
      break;
    }
    case ExprKind::Construct: {
      Construct* c = static_cast<Construct*>(e);
      for (const CallArg& ca : c->args) collectExprDecls(ca.expression);
      break;
    }
    case ExprKind::Field:
      collectExprDecls(static_cast<Field*>(e)->object);
      break;
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(e);
      collectExprDecls(i->object);
      for (Expr* index : i->indices) collectExprDecls(index);
      break;
    }
    case ExprKind::StringSlice: {
      StringSlice* s = static_cast<StringSlice*>(e);
      collectExprDecls(s->object);
      collectExprDecls(s->begin);
      collectExprDecls(s->end);
      break;
    }
    case ExprKind::Await:
      collectExprDecls(static_cast<Await*>(e)->task);
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// Pending-decision usage markers (契约 §18.3).
// ---------------------------------------------------------------------------

void ContractEmitter::markViewAcrossCall(SourceRange r) {
  if (!usedViewAcrossCall_) {
    usedViewAcrossCall_ = true;
    firstViewCallSpan_ = r;
  }
}

void ContractEmitter::markAsyncTempBorrow(SourceRange r) {
  if (!usedAsyncCallBorrowTemp_) {
    usedAsyncCallBorrowTemp_ = true;
    firstAsyncTempSpan_ = r;
  }
}

} // namespace nova
