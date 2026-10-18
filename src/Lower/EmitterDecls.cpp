// Declaration-table filling (mirrors collectDecl's pre-order exactly) and
// function semantic summaries.
#include "nova/Lower/Emitter.h"

#include <cassert>

namespace nova {

namespace cu = nova::ast::v1;

void ContractEmitter::fillDeclarations() {
  for (ModuleInfo* module : sema_.allModules()) {
    for (Decl* d : module->decls) {
      fillDeclTree(d);
    }
  }
}

void ContractEmitter::fillDeclTree(Decl* d) {
  if (!d) return;
  fillOne(d);
  switch (d->kind) {
    case Decl::Kind::Var:
      if (d->var && d->var->initializer) fillExprTree(d->var->initializer);
      break;
    case Decl::Kind::Func: {
      FuncDecl* fn = d->func;
      for (VarDecl* p : fn->params) fillDeclTree(p->decl);
      if (fn->selfParam) fillDeclTree(fn->selfParam->decl);
      if (fn->body) fillBlockTree(fn->body);
      break;
    }
    case Decl::Kind::Class: {
      ClassDecl* klass = d->klass;
      if (klass->initializerSelf) fillDeclTree(klass->initializerSelf->decl);
      for (Decl* m : klass->members) fillDeclTree(m);
      if (klass->synthesizedCtor) fillDeclTree(klass->synthesizedCtor->decl);
      break;
    }
    case Decl::Kind::TypeAlias:
      break;
  }
}

void ContractEmitter::fillBlockTree(Block* b) {
  if (!b) return;
  for (Stmt* s : b->statements) fillStmtTree(s);
  if (b->tail) fillExprTree(b->tail);
}

void ContractEmitter::fillStmtTree(Stmt* s) {
  if (!s) return;
  switch (s->kind) {
    case StmtKind::DeclStmt:
      fillDeclTree(static_cast<DeclStmt*>(s)->decl);
      break;
    case StmtKind::ExprStmt:
      fillExprTree(static_cast<ExprStmt*>(s)->expr);
      break;
    case StmtKind::While: {
      WhileStmt* w = static_cast<WhileStmt*>(s);
      fillExprTree(w->condition);
      fillBlockTree(w->body);
      break;
    }
    case StmtKind::ForRange: {
      ForRangeStmt* f = static_cast<ForRangeStmt*>(s);
      fillDeclTree(f->variable->decl);
      fillExprTree(f->start);
      fillExprTree(f->stop);
      fillExprTree(f->step);
      fillBlockTree(f->body);
      break;
    }
    case StmtKind::ForEach: {
      ForEachStmt* f = static_cast<ForEachStmt*>(s);
      fillDeclTree(f->variable->decl);
      fillExprTree(f->iterable);
      fillBlockTree(f->body);
      break;
    }
    case StmtKind::Return:
      fillExprTree(static_cast<ReturnStmt*>(s)->value);
      break;
    case StmtKind::Yield:
      fillExprTree(static_cast<YieldStmt*>(s)->value);
      break;
    default:
      break;
  }
}

void ContractEmitter::fillExprTree(Expr* e) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::ArrayLit:
      for (Expr* element : static_cast<ArrayLit*>(e)->elements) fillExprTree(element);
      break;
    case ExprKind::Read:
      fillExprTree(static_cast<Read*>(e)->place);
      break;
    case ExprKind::Unary:
      fillExprTree(static_cast<Unary*>(e)->operand);
      break;
    case ExprKind::Binary: {
      Binary* b = static_cast<Binary*>(e);
      fillExprTree(b->lhs);
      fillExprTree(b->rhs);
      break;
    }
    case ExprKind::Convert:
      fillExprTree(static_cast<Convert*>(e)->operand);
      break;
    case ExprKind::MaterializeTemp:
      fillExprTree(static_cast<MaterializeTemp*>(e)->value);
      break;
    case ExprKind::BindRef:
      fillExprTree(static_cast<BindRef*>(e)->place);
      break;
    case ExprKind::Assign: {
      Assign* a = static_cast<Assign*>(e);
      fillExprTree(a->target);
      fillExprTree(a->value);
      break;
    }
    case ExprKind::MultiAssign: {
      MultiAssign* a = static_cast<MultiAssign*>(e);
      for (Expr* target : a->targets) fillExprTree(target);
      for (Expr* value : a->values) fillExprTree(value);
      break;
    }
    case ExprKind::Block: fillBlockTree(static_cast<Block*>(e)); break;
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      fillExprTree(i->condition);
      fillBlockTree(i->thenBlock);
      fillExprTree(i->elseBranch);
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      fillExprTree(m->subject);
      for (MatchArm& arm : m->arms) {
        fillExprTree(arm.pattern);
        fillBlockTree(arm.body);
      }
      fillExprTree(m->elseBlock);
      break;
    }
    case ExprKind::Call: {
      Call* c = static_cast<Call*>(e);
      if (c->receiver) fillExprTree(c->receiver);
      for (const CallArg& ca : c->args) fillExprTree(ca.expression);
      break;
    }
    case ExprKind::Construct: {
      Construct* c = static_cast<Construct*>(e);
      for (const CallArg& ca : c->args) fillExprTree(ca.expression);
      break;
    }
    case ExprKind::Field:
      fillExprTree(static_cast<Field*>(e)->object);
      break;
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(e);
      fillExprTree(i->object);
      for (Expr* index : i->indices) fillExprTree(index);
      break;
    }
    case ExprKind::StringSlice: {
      StringSlice* s = static_cast<StringSlice*>(e);
      fillExprTree(s->object);
      fillExprTree(s->begin);
      fillExprTree(s->end);
      break;
    }
    case ExprKind::Await:
      fillExprTree(static_cast<Await*>(e)->task);
      break;
    default:
      break;
  }
}

void ContractEmitter::fillOne(Decl* d) {
  if (!out_) {
    emissionFailed_ = true;
    return;
  }
  auto idIt = declIds_.find(d);
  if (!d || idIt == declIds_.end()) {
    emissionFailed_ = true;
    return;
  }
  cu::Decl& rec = out_->declarations[idIt->second - 1];
  rec.node = header(d->span, d->synthesized);
  rec.name = d->name;
  rec.module = cu::ModuleId{1}; // patched after the module table is built
  rec.scope = cu::ScopeId{scopeId(d->scope)};
  if (d->ownerClass) rec.owner_class = cu::DeclId{declId(d->ownerClass->decl)};
  rec.visibility = mapVisibility(d->visibility);

  switch (d->kind) {
    case Decl::Kind::Var: {
      cu::VariableDecl v;
      v.type = cu::TypeId{typeId(d->var->type)};
      v.storage = mapStorage(d->var->storage);
      v.binding = mapBinding(d->var->binding);
      v.binding_readonly = d->var->bindingReadonly;
      v.object_readonly = d->var->objectReadonly;
      v.parameter_role = mapParamRole(d->var->paramRole);
      if (d->var->initializer) v.initializer = cu::ExprId{emitExpr(d->var->initializer)};
      rec.payload = std::move(v);
      break;
    }
    case Decl::Kind::Func: {
      FuncDecl* fn = d->func;
      cu::FunctionDecl f;
      for (VarDecl* p : fn->params) f.parameters.push_back(cu::DeclId{declId(p->decl)});
      if (fn->selfParam) f.self_parameter = cu::DeclId{declId(fn->selfParam->decl)};
      cu::ResultSpec rs;
      rs.type = cu::TypeId{typeId(fn->result.type)};
      rs.mode = mapResult(fn->result.mode);
      f.result = rs;
      f.result_type_explicit = fn->resultTypeExplicit;
      f.execution = mapExecution(fn->execution);
      f.linkage = mapLinkage(fn->linkage);
      f.builtin = mapBuiltin(fn->builtin);
      f.is_constructor = fn->isConstructor;
      f.is_static = fn->isStatic;
      f.has_typed_variadic_tail = fn->hasTypedVariadicTail;
      if (fn->overrides) f.overrides = cu::DeclId{declId(fn->overrides->decl)};
      f.function_scope = cu::ScopeId{scopeId(fn->functionScope)};
      if (fn->body) f.body = cu::ExprId{emitExpr(fn->body)};
      rec.payload = std::move(f);
      break;
    }
    case Decl::Kind::Class: {
      ClassDecl* klass = d->klass;
      cu::ClassDecl c;
      if (klass->initializerSelf) {
        c.initializer_self = cu::DeclId{declId(klass->initializerSelf->decl)};
      }
      if (klass->base.decl) {
        cu::BaseClass base;
        base.declaration = cu::DeclId{declId(klass->base.decl->decl)};
        base.inheritance_access = mapVisibility(klass->base.access);
        c.base = base;
      }
      for (Decl* m : klass->members) c.members.push_back(cu::DeclId{declId(m)});
      if (klass->synthesizedCtor) {
        // Implicit constructor is registered after the source members
        // (契约 §13.3: 前端登记 Synthesized FunctionDecl).
        c.members.push_back(cu::DeclId{declId(klass->synthesizedCtor->decl)});
      }
      rec.payload = std::move(c);
      break;
    }
    case Decl::Kind::TypeAlias: {
      cu::TypeAliasDecl t;
      t.canonical_type = cu::TypeId{typeId(d->alias->canonicalType)};
      rec.payload = t;
      break;
    }
  }
}

void ContractEmitter::emitSummary(FuncDecl* fn) {
  if (!fn) return;
  cu::FunctionSemanticSummary s;
  s.function = cu::DeclId{declId(fn->decl)};
  for (std::size_t i = 0; i < fn->paramEffects.size(); ++i) {
    cu::ParameterEffect pe;
    pe.parameter_index = static_cast<std::uint32_t>(i);
    pe.kind = mapEffect(fn->paramEffects[i]);
    s.parameter_effects.push_back(pe);
  }
  s.receiver_effect = mapEffect(fn->receiverEffect);
  for (std::uint32_t idx : fn->returnedBorrowParams) {
    s.returned_borrow_parameters.push_back(idx);
  }
  s.may_return_self_borrow = fn->mayReturnSelfBorrow;
  s.may_return_static_borrow = fn->mayReturnStaticBorrow;
  s.may_return_heap_borrow = fn->mayReturnHeapBorrow;
  out_->function_summaries.push_back(std::move(s));
}

} // namespace nova
