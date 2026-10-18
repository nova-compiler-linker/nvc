// Expression and statement type checking (规范 §3–§7, §12).
#include "nova/Sema/Sema.h"

#include <cmath>
#include <cstring>
#include <set>

namespace nova {

// ---------------------------------------------------------------------------
// Small helpers.
// ---------------------------------------------------------------------------

Expr* Sema::makeIntLiteral(std::int32_t v, SourceRange span, bool synthesized) {
  IntLit* e = ctx.make<IntLit>();
  e->kind = ExprKind::IntLit;
  e->raw = static_cast<std::uint64_t>(v < 0 ? 0 : v);
  e->value = v;
  e->span = span;
  e->synthesized = synthesized;
  e->info.type = bty_.Int;
  e->info.category = Category::Value;
  e->info.access = {true, false, false};
  return e;
}

Expr* Sema::wrapRead(Expr* place) {
  Read* r = ctx.make<Read>();
  r->kind = ExprKind::Read;
  r->place = place;
  r->span = place->span;
  r->info.type = place->info.type;
  r->info.category = Category::Value;
  r->info.access.mayRead = place->info.access.mayRead;
  r->info.access.mayMutateObject = place->info.access.mayMutateObject;
  r->info.completion = place->info.completion;
  r->info.borrow = place->info.borrow; // views keep their source facts (契约 §7.3)
  return r;
}

Expr* Sema::derefToValue(Expr* e) {
  if (e->info.category == Category::Place) return wrapRead(e);
  return e; // Value or Borrow (borrowed views remain usable)
}

Expr* Sema::insertConversion(Expr* e, const Type* to, ConversionOrigin origin) {
  const Type* from = e->info.type;
  if (from == to) return e;
  ConversionKind kind;
  if (from->isChar() && to->isInt()) kind = ConversionKind::CharToInt;
  else if (from->isInt() && to->isFloat()) kind = ConversionKind::IntToFloat;
  else if (from->isFloat() && to->isInt()) kind = ConversionKind::FloatToInt;
  else if (from->isInt() && to->isChar()) kind = ConversionKind::IntToChar;
  else if (from->isClass() && to->isClass()) kind = ConversionKind::DerivedToBase;
  else return e; // caller validated
  Convert* c = ctx.make<Convert>();
  c->kind = ExprKind::Convert;
  c->convKind = kind;
  c->origin = origin;
  c->operand = e;
  c->span = e->span;
  c->info.type = to;
  c->info.category = Category::Value;
  c->info.access = e->info.access;
  c->info.access.mayWritePlace = false;
  c->info.completion = e->info.completion;
  c->info.borrow = e->info.borrow;
  return c;
}

const Type* Sema::commonNumericType(const Type* a, const Type* b) const {
  if (a == b) return a;
  if ((a->isInt() && b->isFloat()) || (a->isFloat() && b->isInt())) return bty_.Float;
  return nullptr;
}

// ---------------------------------------------------------------------------
// Name resolution.
// ---------------------------------------------------------------------------

std::vector<Decl*> Sema::lookupInModule(ModuleInfo* module, const std::string& name) const {
  if (!module || !module->scope) return {};
  return module->scope->find(name);
}

bool Sema::scopeWithin(const Scope* inner, const Scope* outer) {
  for (const Scope* s = inner; s; s = s->parent) {
    if (s == outer) return true;
  }
  return false;
}

bool Sema::canAccessMember(Visibility vis, ClassDecl* memberClass) const {
  switch (vis) {
    case Visibility::Public: return true;
    case Visibility::Protected:
      return curClass_ != nullptr && classDerivesFrom(curClass_, memberClass);
    case Visibility::Private:
      return curClass_ == memberClass;
  }
  return false;
}

Sema::ResolvedName Sema::resolveNameExpr(const std::vector<std::string>& parts,
                                         SourceRange span) {
  ResolvedName r;
  if (parts.empty()) return r;

  if (parts.size() == 1) {
    const std::string& n = parts[0];
    // 1. Block/function locals and parameters (innermost first, §2.1 [1]).
    for (Scope* s = curScope_; s; s = s->parent) {
      if (s->kind == ScopeKind::Module || s->kind == ScopeKind::Package) break;
      std::vector<Decl*> found = s->find(n);
      if (!found.empty()) {
        Decl* last = found.back();
        if (last->kind == Decl::Kind::Var) {
          r.kind = ResolvedName::Var;
          r.var = last->var;
          return r;
        }
        if (last->kind == Decl::Kind::TypeAlias) {
          r.kind = ResolvedName::AliasT;
          r.alias = last->alias;
          return r;
        }
        if (last->kind == Decl::Kind::Class) {
          r.kind = ResolvedName::ClassT;
          r.klass = last->klass;
          return r;
        }
      }
    }
    // 2. Class members of the enclosing class chain (derived shadows base).
    if (curClass_) {
      for (ClassDecl* c = curClass_; c; c = c->base.decl) {
        std::vector<Decl*> fields, methods;
        for (Decl* m : c->members) {
          if (m->name != n) continue;
          if (m->kind == Decl::Kind::Var && m->var->storage == Storage::InstanceField) {
            fields.push_back(m);
          } else if (m->kind == Decl::Kind::Func) {
            methods.push_back(m);
          }
        }
        if (!fields.empty()) {
          r.kind = ResolvedName::Var;
          r.var = fields.back()->var;
          return r;
        }
        if (!methods.empty()) {
          r.kind = ResolvedName::FuncGroup;
          for (Decl* m : methods) r.funcs.push_back(m->func);
          return r;
        }
      }
    }
    // 3. Module top-level declarations.
    if (curModule_) {
      std::vector<Decl*> found = curModule_->scope->find(n);
      if (!found.empty()) {
        Decl* d = found.back();
        for (Decl* candidate : found) {
          if (candidate->kind == Decl::Kind::Var) {
            r.kind = ResolvedName::Var;
            r.var = candidate->var;
            return r;
          }
        }
        switch (d->kind) {
          case Decl::Kind::Var: r.kind = ResolvedName::Var; r.var = d->var; return r;
          case Decl::Kind::Func:
            r.kind = ResolvedName::FuncGroup;
            for (Decl* f : found) {
              if (f->kind == Decl::Kind::Func) r.funcs.push_back(f->func);
            }
            return r;
          case Decl::Kind::Class: r.kind = ResolvedName::ClassT; r.klass = d->klass; return r;
          case Decl::Kind::TypeAlias: r.kind = ResolvedName::AliasT; r.alias = d->alias; return r;
        }
      }
    }
    // 4. Imported module bare names (import pkg::module;).
    if (curModule_) {
      for (ModuleInfo* imp : curModule_->imports) {
        std::vector<Decl*> found = lookupInModule(imp, n);
        if (found.empty()) continue;
        Decl* d = found.back();
        switch (d->kind) {
          case Decl::Kind::Var: r.kind = ResolvedName::Var; r.var = d->var; return r;
          case Decl::Kind::Func:
            r.kind = ResolvedName::FuncGroup;
            for (Decl* f : found) {
              if (f->kind == Decl::Kind::Func) r.funcs.push_back(f->func);
            }
            return r;
          case Decl::Kind::Class: r.kind = ResolvedName::ClassT; r.klass = d->klass; return r;
          case Decl::Kind::TypeAlias: r.kind = ResolvedName::AliasT; r.alias = d->alias; return r;
        }
      }
    }
    // 5. uni preimported names.
    {
      std::vector<Decl*> found = lookupInModule(uniModule_, n);
      if (!found.empty()) {
        Decl* d = found.back();
        if (d->kind == Decl::Kind::Func) {
          r.kind = ResolvedName::FuncGroup;
          r.funcs.push_back(d->func);
          return r;
        }
      }
    }
    return r; // NotFound
  }

  // Qualified names (§11.3 [6]).
  const std::string& head = parts[0];
  ModuleInfo* module = nullptr;
  std::size_t idx = 0;
  if (head == "uni") {
    module = uniModule_;
    idx = 1;
  } else if (head == "math") {
    module = mathModule_;
    idx = 1;
  } else if (head == packageName_) {
    if (parts.size() < 2) return r;
    module = findModule(packageName_, parts[1]);
    idx = 2;
    if (!module) return r;
    if (idx == parts.size()) {
      r.kind = ResolvedName::ModuleT;
      r.module = module;
      return r;
    }
  } else if (curModule_) {
    module = findModule(packageName_, head); // own or sibling module
    if (module) {
      idx = 1;
    } else {
      for (ModuleInfo* imp : curModule_->imports) {
        if (imp->moduleName == head || imp->packageName == head) {
          module = imp;
          idx = 1;
          break;
        }
      }
    }
  }
  if (!module) {
    // Class-qualified static access: Class::member.
    std::vector<Decl*> found;
    if (curModule_) found = curModule_->scope->find(head);
    if (found.empty() && curScope_) {
      for (Scope* s = curScope_; s; s = s->parent) {
        found = s->find(head);
        if (!found.empty()) break;
        if (s->kind == ScopeKind::Module || s->kind == ScopeKind::Package) break;
      }
    }
    ClassDecl* klass = nullptr;
    for (Decl* f : found) {
      if (f->kind == Decl::Kind::Class) klass = f->klass;
    }
    if (klass && parts.size() == 2) {
      for (Decl* m : klass->members) {
        if (m->name != parts[1]) continue;
        if (m->kind == Decl::Kind::Var && m->var->storage == Storage::StaticField) {
          r.kind = ResolvedName::Var;
          r.var = m->var;
          return r;
        }
        if (m->kind == Decl::Kind::Func && m->func->isStatic) {
          r.kind = ResolvedName::FuncGroup;
          r.funcs.push_back(m->func);
          return r;
        }
      }
    }
    return r;
  }

  // Walk the remaining parts through the module.
  for (std::size_t i = idx; i < parts.size(); ++i) {
    std::vector<Decl*> found = lookupInModule(module, parts[i]);
    if (found.empty()) return r;
    Decl* d = found.back();
    if (i + 1 == parts.size()) {
      for (Decl* candidate : found) {
        if (candidate->kind == Decl::Kind::Func) {
          r.kind = ResolvedName::FuncGroup;
          for (Decl* f : found) {
            if (f->kind == Decl::Kind::Func) r.funcs.push_back(f->func);
          }
          return r;
        }
      }
      switch (d->kind) {
        case Decl::Kind::Var: r.kind = ResolvedName::Var; r.var = d->var; return r;
        case Decl::Kind::Func:
          r.kind = ResolvedName::FuncGroup;
          for (Decl* f : found) {
            if (f->kind == Decl::Kind::Func) r.funcs.push_back(f->func);
          }
          return r;
        case Decl::Kind::Class: r.kind = ResolvedName::ClassT; r.klass = d->klass; return r;
        case Decl::Kind::TypeAlias: r.kind = ResolvedName::AliasT; r.alias = d->alias; return r;
      }
    }
    if (d->kind == Decl::Kind::Class && i + 2 == parts.size()) {
      // pkg::Class::staticMember
      for (Decl* m : d->klass->members) {
        if (m->name != parts[i + 1]) continue;
        if (m->kind == Decl::Kind::Var && m->var->storage == Storage::StaticField) {
          r.kind = ResolvedName::Var;
          r.var = m->var;
          return r;
        }
        if (m->kind == Decl::Kind::Func && m->func->isStatic) {
          r.kind = ResolvedName::FuncGroup;
          r.funcs.push_back(m->func);
          return r;
        }
      }
      return r;
    }
    return r;
  }
  (void)span;
  return r;
}

// ---------------------------------------------------------------------------
// Statements.
// ---------------------------------------------------------------------------

void Sema::checkStmtList(const std::vector<Stmt*>& stmts, Scope*) {
  for (std::size_t i = 0; i < stmts.size(); ++i) {
    Stmt* replaced = checkStmt(stmts[i]);
    if (replaced != stmts[i]) {
      // For-loop normalization replaces the node in place via const_cast-free
      // rebuild: caller vectors hold Stmt*; we overwrite through the block.
      const_cast<std::vector<Stmt*>&>(stmts)[i] = replaced;
    }
  }
}

Stmt* Sema::checkStmt(Stmt* s) {
  switch (s->kind) {
    case StmtKind::ExprStmt: {
      ExprStmt* es = static_cast<ExprStmt*>(s);
      es->expr = checkExpr(es->expr, /*valueContext=*/false);
      return es;
    }
    case StmtKind::DeclStmt:
      checkDeclStmt(static_cast<DeclStmt*>(s));
      return s;
    case StmtKind::While: {
      WhileStmt* w = static_cast<WhileStmt*>(s);
      Expr* cond = checkExpr(w->condition, false);
      cond = derefToValue(cond);
      if (!cond->info.type->isBool()) {
        error(diag::TypeMismatch, "'while' condition must be bool; no truthiness "
                                  "conversion exists (§5.4 [1])",
              cond->span);
      }
      w->condition = cond;
      checkLoopBody(w->body, w);
      return w;
    }
    case StmtKind::ForEach:
      return checkForStmt(static_cast<ForEachStmt*>(s));
    case StmtKind::ForRange:
      return s;
    case StmtKind::Return:
      checkReturn(static_cast<ReturnStmt*>(s));
      return s;
    case StmtKind::Break:
    case StmtKind::Continue: {
      if (loopStack_.empty()) {
        error(diag::BadJumpTarget,
              std::string(s->kind == StmtKind::Break ? "'break'" : "'continue'") +
                  " must appear inside a loop (§5.4 [4])",
              s->span);
        return s;
      }
      if (s->kind == StmtKind::Break) {
        static_cast<BreakStmt*>(s)->loop = loopStack_.back();
      } else {
        static_cast<ContinueStmt*>(s)->loop = loopStack_.back();
      }
      return s;
    }
    case StmtKind::Yield: {
      YieldStmt* y = static_cast<YieldStmt*>(s);
      if (!curFunc_ || !curFunc_->isGenerator()) {
        error(diag::YieldRule,
              "'yield' is only valid inside an async generator function (§12.3 [6])",
              s->span);
        return y;
      }
      y->function = curFunc_;
      bool savedNone = noneAllowed_;
      noneAllowed_ = false;
      Expr* value = checkExpr(y->value, true);
      noneAllowed_ = savedNone;
      value = derefToValue(value);
      if (curFunc_->result.type && value->info.type != curFunc_->result.type) {
        Expr* conv = insertConversion(value, curFunc_->result.type, ConversionOrigin::Implicit);
        if (conv->info.type != curFunc_->result.type) {
          error(diag::TypeMismatch,
                "yield value type " + value->info.type->describe() +
                    " does not match generator element type " +
                    curFunc_->result.type->describe(),
                value->span);
        } else {
          value = conv;
        }
      }
      y->value = value;
      return y;
    }
  }
  return s;
}

void Sema::checkLoopBody(Block* body, Stmt* loop) {
  loopStack_.push_back(loop);
  Scope* saved = curScope_;
  Scope* savedTask = curTaskOwnerScope_;
  if (!body->scope) body->scope = makeScope(ScopeKind::Block, curScope_, curModule_);
  curScope_ = body->scope;
  curTaskOwnerScope_ = body->scope;
  checkStmtList(body->statements, body->scope);
  if (body->tail) {
    // Loops are statements; a tail expression is evaluated and discarded.
    bool savedNone = noneAllowed_;
    noneAllowed_ = true;
    body->tail = checkExpr(body->tail, false);
    noneAllowed_ = savedNone;
  }
  body->info.type = bty_.Void;
  body->info.category = Category::Void;
  body->info.access = {true, false, false};
  body->info.completion = Completion::MayComplete;
  computeBlockCompletion(body);
  curScope_ = saved;
  curTaskOwnerScope_ = savedTask;
  loopStack_.pop_back();
}

void Sema::checkDeclStmt(DeclStmt* s) {
  Decl* d = s->decl;
  if (d->kind == Decl::Kind::TypeAlias) {
    // Local type aliases: resolve and register (§6.1, S-37 allows these).
    const ParsedType* pt = nullptr;
    for (ParseOutput* po : parseOutputs_) {
      auto found = po->pendingAliasTypes.find(d->alias);
      if (found != po->pendingAliasTypes.end()) {
        pt = found->second.get();
        break;
      }
    }
    if (pt) d->alias->canonicalType = resolveTypeExpr(*pt, false);
    d->scope = curScope_;
    curScope_->add(d);
    return;
  }

  VarDecl* var = d->var;
  d->scope = curScope_;
  d->module = curModule_;

  if (var->binding == BindingMode::Value && var->storage == Storage::Local) {
    resolveLocalSignature(var, d->span);
  }

  if (var->binding != BindingMode::Value) {
    // Alias binding: let &x = place; (§7.1 [3]).
    if (!var->initializer) {
      error(diag::BorrowMode, "reference bindings require an initializer", d->span);
      return;
    }
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    Expr* init = checkExpr(var->initializer, true);
    noneAllowed_ = savedNone;
    // String slices always bind as read-only views (契约 §5.2/§16.1).
    if (init->kind == ExprKind::StringSlice) {
      var->binding = BindingMode::ReadOnlyAlias;
      var->objectReadonly = true;
    }
    BindingMode mode = var->binding == BindingMode::Value ? BindingMode::MutableAlias
                                                          : var->binding;
    const bool isView = init->kind == ExprKind::StringSlice &&
                        init->info.category == Category::Borrow;
    if (!isView) init = checkLvalue(init);
    if (!isView && !isStablePlace(init) && mode != BindingMode::CallReadOnlyAlias) {
      error(diag::BorrowLifetime,
            "reference bindings require a stable place; literals and temporaries are "
            "not allowed here (§7.1 [3])",
            init->span);
    }
    if (!isView && mode == BindingMode::MutableAlias && !init->info.access.mayWritePlace) {
      error(diag::BorrowMode,
            "mutable references ('&T') can only bind writable stable places (§7.1)",
            init->span);
    }
    BindRef* bind = ctx.make<BindRef>();
    bind->kind = ExprKind::BindRef;
    bind->place = init;
    bind->mode = mode;
    bind->span = init->span;
    bind->info.type = init->info.type;
    bind->info.category = Category::Borrow;
    bind->info.access = init->info.access;
    bind->info.borrow = isView ? init->info.borrow : factForPlace(init);
    var->initializer = bind;
    if (!var->type) var->type = init->info.type;
    else if (var->type != init->info.type) {
      error(diag::TypeMismatch,
            "reference binding type " + var->type->describe() + " does not match " +
                init->info.type->describe(),
            d->span);
    }
    var->borrow = bind->info.borrow;
    curScope_->add(d);
    return;
  }

  // Value binding.
  if (var->initializer) {
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    if (var->type) {
      var->initializer = checkExprWithTarget(var->initializer, var->type, true);
    } else {
      Expr* init = derefToValue(checkExpr(var->initializer, true));
      if (!init->info.type) {
        // The underlying expression already emitted its diagnostic. Keep the
        // declaration well-formed so later semantic passes can continue.
        var->type = bty_.Void;
      } else if (init->info.type->isVoid()) {
        error(diag::VoidInValueContext, "void expressions cannot initialize variables (§3.3 [5])",
              init->span);
        var->type = bty_.Void;
      } else {
        var->type = init->info.type;
      }
      var->initializer = init;
    }
    noneAllowed_ = savedNone;
    // Borrow-typed initializers (views, borrow returns) bind read-only aliases.
    if (var->initializer->info.category == Category::Borrow && var->type &&
        !var->type->isTask() &&
        !var->type->isStream()) {
      var->binding = BindingMode::ReadOnlyAlias;
      var->objectReadonly = true;
      var->borrow = var->initializer->info.borrow;
    }
  } else {
    if (!var->type) {
      error(diag::Syntax, "'let' requires a type annotation or an initializer (§6.1 [1])",
            d->span);
      var->type = bty_.Void;
    }
    if (var->type->isVoid()) {
      error(diag::TypeMismatch, "variables cannot have type void (§3.3 [5])", d->span);
    }
  }
  curScope_->add(d);
}

Stmt* Sema::checkForStmt(ForEachStmt* s) {
  // range(...) normalization (§5.4 [2], 契约 §12.3).
  if (s->iterable->kind == ExprKind::CallSite) {
    CallSite* call = static_cast<CallSite*>(s->iterable);
    if (call->callee->kind == ExprKind::Name &&
        static_cast<Name*>(call->callee)->parts.size() == 1 &&
        static_cast<Name*>(call->callee)->parts[0] == "range") {
      if (call->args.size() < 1 || call->args.size() > 3) {
        error(diag::CallArity, "range accepts 1 to 3 arguments (S-40)", s->iterable->span);
      }
      std::vector<Expr*> values;
      for (Expr* a : call->args) {
        Expr* v = checkExpr(a, false);
        v = derefToValue(v);
        if (v->info.type->isChar()) {
          error(diag::TypeMismatch, "range arguments must be int; convert with int(c)", v->span);
        } else if (!v->info.type->isInt()) {
          error(diag::TypeMismatch,
                "range arguments must be int, got " + v->info.type->describe(), v->span);
        }
        values.push_back(v);
      }
      if (values.size() == 1) values.insert(values.begin(), makeIntLiteral(0, s->iterable->span));
      if (values.size() == 2) values.push_back(makeIntLiteral(1, s->iterable->span));
      // Malformed arity has already been diagnosed; keep recovery fields valid.
      while (values.size() < 3) values.push_back(makeIntLiteral(1, s->iterable->span));
      ForRangeStmt* fr = ctx.make<ForRangeStmt>();
      fr->kind = StmtKind::ForRange;
      fr->span = s->span;
      fr->variable = s->variable;
      fr->variable->type = bty_.Int;
      fr->iterationScope = makeScope(ScopeKind::Iteration,
                                      curTaskOwnerScope_ ? curTaskOwnerScope_ : curScope_,
                                      curModule_);
      fr->start = values[0];
      fr->stop = values[1];
      fr->step = values[2];
      fr->body = s->body;
      fr->variable->decl->scope = fr->iterationScope;
      loopStack_.push_back(fr);
      Scope* saved = curScope_;
      Scope* savedTask = curTaskOwnerScope_;
      curScope_ = fr->iterationScope;
      curTaskOwnerScope_ = fr->iterationScope;
      curScope_->add(fr->variable->decl);
      if (!fr->body->scope) {
        fr->body->scope = makeScope(ScopeKind::Block, fr->iterationScope, curModule_);
      }
      curScope_ = fr->body->scope;
      curTaskOwnerScope_ = fr->body->scope;
      checkStmtList(fr->body->statements, fr->body->scope);
      if (fr->body->tail) {
        bool savedNone = noneAllowed_;
        noneAllowed_ = true;
        fr->body->tail = checkExpr(fr->body->tail, false);
        noneAllowed_ = savedNone;
      }
      fr->body->info.type = bty_.Void;
      fr->body->info.category = Category::Void;
      fr->body->info.access = {true, false, false};
      fr->body->info.completion = Completion::MayComplete;
      computeBlockCompletion(fr->body);
      curScope_ = saved;
      curTaskOwnerScope_ = savedTask;
      loopStack_.pop_back();
      return fr;
    }
  }

  // General for-in over sequences (S-39).
  Expr* it = checkExpr(s->iterable, false);
  IterableKind kind = IterableKind::Array;
  const Type* elem = nullptr;
  if (it->info.type->isFixedArray()) {
    kind = IterableKind::Array;
    elem = it->info.type->fixedElem;
  } else if (it->info.type->isArrayParam()) {
    if (!it->info.type->paramElem) {
      error(diag::ArrayShape, "bare '&array' parameters cannot be iterated (S-35)",
            it->span);
      elem = bty_.Int;
    } else {
      kind = IterableKind::Array;
      elem = it->info.type->paramElem;
    }
  } else if (it->info.type->isString()) {
    kind = it->info.category == Category::Borrow ? IterableKind::StringSlice
                                                 : IterableKind::String;
    elem = bty_.Char;
  } else if (it->info.type->isStream()) {
    kind = IterableKind::Stream;
    elem = it->info.type->streamElem;
    if (!curFunc_ || curFunc_->execution == ExecutionKind::Sync) {
      error(diag::AsyncRule,
            "iterating a stream must happen inside an async function (§12.3 [4])",
            it->span);
    }
  } else {
    error(diag::TypeMismatch,
          "cannot iterate over " + it->info.type->describe() +
              ": only range, arrays, strings, string slices and streams are iterable (S-39)",
          it->span);
    elem = bty_.Int;
    kind = IterableKind::Array;
  }

  s->iterKind = kind;
  s->iterable = derefToValue(it); // iterable evaluated exactly once (§12.4 契约)
  s->variable->type = elem;
  s->iterationScope = makeScope(ScopeKind::Iteration,
                                curTaskOwnerScope_ ? curTaskOwnerScope_ : curScope_, curModule_);
  s->variable->decl->scope = s->iterationScope;
  loopStack_.push_back(s);
  Scope* saved = curScope_;
  Scope* savedTask = curTaskOwnerScope_;
  curScope_ = s->iterationScope;
  curTaskOwnerScope_ = s->iterationScope;
  curScope_->add(s->variable->decl);
  if (!s->body->scope) {
    s->body->scope = makeScope(ScopeKind::Block, s->iterationScope, curModule_);
  }
  curScope_ = s->body->scope;
  curTaskOwnerScope_ = s->body->scope;
  checkStmtList(s->body->statements, s->body->scope);
  if (s->body->tail) {
    bool savedNone = noneAllowed_;
    noneAllowed_ = true;
    s->body->tail = checkExpr(s->body->tail, false);
    noneAllowed_ = savedNone;
  }
  s->body->info.type = bty_.Void;
  s->body->info.category = Category::Void;
  s->body->info.access = {true, false, false};
  s->body->info.completion = Completion::MayComplete;
  computeBlockCompletion(s->body);
  curScope_ = saved;
  curTaskOwnerScope_ = savedTask;
  loopStack_.pop_back();
  return s;
}

void Sema::checkReturn(ReturnStmt* r) {
  if (!curFunc_) return;
  r->function = curFunc_;

  if (curFunc_->isGenerator()) {
    if (r->value && r->value->kind != ExprKind::NoneLit) {
      error(diag::YieldRule, "generator bodies must not return values (§12.3 [3])", r->span);
    }
    r->value = nullptr;
    return;
  }

  if (r->value && r->value->kind == ExprKind::NoneLit) {
    // `return none;` normalizes to a valueless return (契约 §16.1).
    if (curFunc_->result.mode == ResultMode::Value &&
        (!curFunc_->result.type || curFunc_->result.type->isVoid())) {
      r->value = nullptr;
      return;
    }
    error(diag::NoneMisplaced,
          "'return none' is only valid in functions returning void (§3.3 [5])", r->value->span);
    r->value = nullptr;
    return;
  }

  if (curFunc_->result.mode != ResultMode::Value) {
    // Explicit borrow return: the expression must be a place (§7.1 [4]).
    if (!r->value) {
      error(diag::TypeMismatch, "borrow-returning functions must return a place", r->span);
      return;
    }
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    Expr* place = checkExpr(r->value, true);
    noneAllowed_ = savedNone;
    if (place->info.category != Category::Place && place->info.category != Category::Borrow) {
      error(diag::NotLvalue,
            "reference returns must return a place; returning temporaries is forbidden (§7.1 [4])",
            place->span);
    }
    BindingMode mode = curFunc_->result.mode == ResultMode::MutableBorrow
                           ? BindingMode::MutableAlias
                           : BindingMode::ReadOnlyAlias;
    BindRef* bind = ctx.make<BindRef>();
    bind->kind = ExprKind::BindRef;
    bind->place = place;
    bind->mode = mode;
    bind->span = place->span;
    bind->info.type = place->info.type;
    bind->info.category = Category::Borrow;
    bind->info.access = place->info.access;
    bind->info.borrow = factForPlace(place);
    r->value = bind;
    return;
  }

  if (!r->value) return; // void return

  if (!curFunc_->result.type || curFunc_->result.type->isVoid()) {
    if (curFunc_->resultTypeExplicit && curFunc_->result.type &&
        curFunc_->result.type->isVoid()) {
      error(diag::TypeMismatch, "void functions cannot return values (§8.1 [4])", r->value->span);
      return;
    }
    // Infer the result type from the first valued return (§8.1 [2], S-32).
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    Expr* value = checkExpr(r->value, true);
    noneAllowed_ = savedNone;
    value = derefToValue(value);
    if (value->info.type->isVoid()) {
      error(diag::VoidInValueContext, "void expression in return position", value->span);
      return;
    }
    curFunc_->result.type = value->info.type;
    r->value = value;
    return;
  }

  r->value = checkExprWithTarget(r->value, curFunc_->result.type, true);
  r->value = derefToValue(r->value);
}

// ---------------------------------------------------------------------------
// Expressions.
// ---------------------------------------------------------------------------

Expr* Sema::checkExprWithTarget(Expr* e, const Type* targetType, bool valueContext) {
  Expr* checked = checkExpr(e, valueContext);
  if (!targetType) {
    // Broken target (error already reported); keep the node usable.
    return derefToValue(checked);
  }
  if (checked->info.category == Category::Void) {
    error(diag::VoidInValueContext,
          "void expressions cannot be used as values (only as statements) (§3.3 [5])",
          checked->span);
    return checked;
  }
  checked = derefToValue(checked);
  const Type* from = checked->info.type;
  if (from == targetType) return checked;

  // Numeric promotion chain char → int → float (§3.6 [1]).
  if ((from->isChar() || from->isInt()) && targetType->isInt()) {
    return insertConversion(checked, targetType, ConversionOrigin::Implicit);
  }
  if ((from->isChar() || from->isInt() || from->isFloat()) && targetType->isFloat()) {
    return insertConversion(checked, targetType, ConversionOrigin::Implicit);
  }
  // Class upcast (§3.6 [1], S-33/S-36).
  if (from->isClass() && targetType->isClass() &&
      classDerivesFrom(from->classDecl, targetType->classDecl)) {
    return insertConversion(checked, targetType, ConversionOrigin::Implicit);
  }
  error(diag::TypeMismatch,
        "cannot convert " + from->describe() + " to " + targetType->describe(), checked->span);
  return checked;
}

Expr* Sema::checkExpr(Expr* e, bool valueContext) {
  if (!e) return nullptr;
  switch (e->kind) {
    case ExprKind::BoolLit: {
      e->info.type = bty_.Bool;
      e->info.category = Category::Value;
      e->info.access = {true, false, false};
      return e;
    }
    case ExprKind::CharLit: {
      CharLit* c = static_cast<CharLit*>(e);
      if (c->value > 127) {
        error(diag::BadLiteral, "written character literals are limited to ASCII 0-127 (§1.5)",
              e->span);
      }
      e->info.type = bty_.Char;
      e->info.category = Category::Value;
      e->info.access = {true, false, false};
      return e;
    }
    case ExprKind::IntLit: {
      IntLit* lit = static_cast<IntLit*>(e);
      if (lit->raw > 2147483648ull) {
        error(diag::IntLiteralRange,
              "integer literal out of int range [-2147483648, 2147483647] (§1.5, S-52)",
              e->span);
      } else if (lit->raw == 2147483648ull) {
        // Only legal as the operand of unary minus; error here otherwise.
        error(diag::IntLiteralRange,
              "integer literal 2147483648 is out of range; write -2147483648 (S-52)",
              e->span);
      }
      lit->value = static_cast<std::int32_t>(lit->raw);
      e->info.type = bty_.Int;
      e->info.category = Category::Value;
      e->info.access = {true, false, false};
      return e;
    }
    case ExprKind::FloatLit: {
      FloatLit* f = static_cast<FloatLit*>(e);
      std::memcpy(&f->bits, &f->value, 8);
      if (std::isinf(f->value)) {
        note2(Severity::Warning, diag::FloatOverflow,
              "floating literal out of binary64 range: using ±infinity (§1.5)", e->span);
      }
      e->info.type = bty_.Float;
      e->info.category = Category::Value;
      e->info.access = {true, false, false};
      return e;
    }
    case ExprKind::StringLit: {
      e->info.type = bty_.String;
      e->info.category = Category::Value;
      e->info.access = {true, false, true};
      e->info.borrow = makeFact(BorrowOrigin::StaticStorage, nullptr, nullptr, packageScope_);
      return e;
    }
    case ExprKind::NoneLit: {
      if (!noneAllowed_) {
        error(diag::NoneMisplaced,
              "'none' is only valid as 'return none' or as a block tail expression (S-48)",
              e->span);
      }
      e->info.type = bty_.Void;
      e->info.category = Category::Void;
      e->info.access = {false, false, false};
      return e;
    }
    case ExprKind::ArrayLit: {
      ArrayLit* lit = static_cast<ArrayLit*>(e);
      return checkArrayLiteral(lit, nullptr);
    }
    case ExprKind::Name:
      return checkName(static_cast<Name*>(e), valueContext);
    case ExprKind::Field:
      return checkField(static_cast<Field*>(e), valueContext);
    case ExprKind::CallSite:
      return checkCallSite(static_cast<CallSite*>(e), valueContext);
    case ExprKind::Index:
      return checkIndex(static_cast<Index*>(e), valueContext);
    case ExprKind::StringSlice:
      return checkStringSlice(static_cast<StringSlice*>(e), valueContext);
    case ExprKind::Unary:
      return checkUnary(static_cast<Unary*>(e), valueContext);
    case ExprKind::Binary:
      return checkBinary(static_cast<Binary*>(e), valueContext);
    case ExprKind::Block:
      return checkBlockExpr(static_cast<Block*>(e), valueContext);
    case ExprKind::If:
      return checkIfExpr(static_cast<If*>(e), valueContext);
    case ExprKind::Match:
      return checkMatchExpr(static_cast<Match*>(e), valueContext);
    case ExprKind::Await:
      return checkAwait(static_cast<Await*>(e), valueContext);
    case ExprKind::Assign: {
      Assign* a = static_cast<Assign*>(e);
      Expr* target = checkLvalue(a->target);
      if (!target->info.type) {
        // Broken target (error already reported).
        checkExpr(a->value, valueContext);
        a->target = target;
        a->info.type = bty_.Void;
        a->info.category = Category::Void;
        a->info.completion = Completion::MayComplete;
        return a;
      }
      Expr* value = checkExprWithTarget(a->value, target->info.type, valueContext);
      a->target = target;
      a->value = value;
      a->info.type = bty_.Void;
      a->info.category = Category::Void;
      a->info.access = {false, false, false};
      a->info.completion = value->info.completion == Completion::NoNormalCompletion
                               ? Completion::NoNormalCompletion
                               : Completion::MayComplete;
      return a;
    }
    case ExprKind::MultiAssign: {
      MultiAssign* m = static_cast<MultiAssign*>(e);
      if (m->targets.size() != m->values.size()) {
        error(diag::Syntax, "multiple assignment targets and values must be equal in number (§4.7)",
              e->span);
      }
      Completion completion = Completion::MayComplete;
      std::size_t n = std::min(m->targets.size(), m->values.size());
      for (std::size_t i = 0; i < n; ++i) {
        Expr* target = checkLvalue(m->targets[i]);
        if (!target->info.type) {
          checkExpr(m->values[i], valueContext);
          m->targets[i] = target;
          continue;
        }
        Expr* value = checkExprWithTarget(m->values[i], target->info.type, valueContext);
        m->targets[i] = target;
        m->values[i] = value;
        if (value->info.completion == Completion::NoNormalCompletion) {
          completion = Completion::NoNormalCompletion;
        }
      }
      m->info.type = bty_.Void;
      m->info.category = Category::Void;
      m->info.access = {false, false, false};
      m->info.completion = completion;
      return m;
    }
    case ExprKind::DeclRef:
    case ExprKind::Read:
    case ExprKind::Convert:
    case ExprKind::MaterializeTemp:
    case ExprKind::BindRef:
    case ExprKind::Call:
    case ExprKind::Construct:
      // Already-checked nodes (rewrites); keep info as-is.
      return e;
  }
  return e;
}

void Sema::note2(Severity sev, const char* code, std::string msg, SourceRange r) {
  diags.report(sev, code, std::move(msg), r);
}

// ---------------------------------------------------------------------------
// Borrow facts.
// ---------------------------------------------------------------------------

BorrowFact* Sema::makeFact(BorrowOrigin origin, VarDecl* root, Expr* owner, Scope* region,
                           std::vector<BorrowFact*> deps) {
  BorrowFact* f = ctx.make<BorrowFact>();
  f->origin = origin;
  f->rootDecl = root;
  f->ownerValue = owner;
  f->useRegion = region;
  f->dependencies = std::move(deps);
  f->check = LifetimeCheck::ProvenStatic;
  return f;
}

BorrowFact* Sema::factForPlace(Expr* place) {
  if (place->info.borrow) return place->info.borrow;
  switch (place->kind) {
    case ExprKind::DeclRef: {
      VarDecl* var = static_cast<DeclRef*>(place)->var;
      BorrowOrigin origin = BorrowOrigin::LocalSlot;
      if (var->storage == Storage::Parameter) {
        origin = var->binding == BindingMode::Value ? BorrowOrigin::ParameterSlot
                                                    : BorrowOrigin::ParameterBorrow;
      } else if (var->storage == Storage::StaticField ||
                 var->storage == Storage::GlobalConstant) {
        origin = BorrowOrigin::StaticStorage;
      }
      Scope* region = var->decl->scope ? var->decl->scope
                                       : (curFunc_ ? curFunc_->functionScope : packageScope_);
      BorrowFact* f = makeFact(origin, var, nullptr, region);
      place->info.borrow = f;
      return f;
    }
    case ExprKind::Field:
    case ExprKind::Index: {
      Expr* obj = place->kind == ExprKind::Field
                      ? static_cast<Field*>(place)->object
                      : static_cast<Index*>(place)->object;
      BorrowFact* ownerFact = obj ? obj->info.borrow : nullptr;
      BorrowFact* f = makeFact(BorrowOrigin::HeapInterior,
                               ownerFact ? ownerFact->rootDecl : nullptr, obj,
                               curFunc_ ? curFunc_->functionScope : packageScope_,
                               ownerFact ? std::vector<BorrowFact*>{ownerFact}
                                         : std::vector<BorrowFact*>{});
      place->info.borrow = f;
      return f;
    }
    default:
      return makeFact(BorrowOrigin::LocalSlot, nullptr, nullptr,
                      curFunc_ ? curFunc_->functionScope : packageScope_);
  }
}

Scope* Sema::lifetimeOfPlace(Expr* place) {
  switch (place->kind) {
    case ExprKind::DeclRef: {
      VarDecl* var = static_cast<DeclRef*>(place)->var;
      if (var->storage == Storage::StaticField || var->storage == Storage::GlobalConstant) {
        return packageScope_;
      }
      if (var->storage == Storage::Parameter) return curFunc_ ? curFunc_->functionScope : packageScope_;
      return var->decl->scope ? var->decl->scope : packageScope_;
    }
    case ExprKind::Field:
    case ExprKind::Index: {
      Expr* obj = place->kind == ExprKind::Field ? static_cast<Field*>(place)->object
                                                 : static_cast<Index*>(place)->object;
      while (obj && obj->kind == ExprKind::Read) obj = static_cast<Read*>(obj)->place;
      return obj ? lifetimeOfPlace(obj) : packageScope_;
    }
    case ExprKind::Read:
      return lifetimeOfPlace(static_cast<Read*>(place)->place);
    default:
      return packageScope_; // static storage fallback (literals)
  }
}

bool Sema::isStablePlace(Expr* place) {
  switch (place->kind) {
    case ExprKind::DeclRef: {
      VarDecl* var = static_cast<DeclRef*>(place)->var;
      return var->storage == Storage::Local || var->storage == Storage::Parameter ||
             var->storage == Storage::StaticField || var->storage == Storage::GlobalConstant ||
             var->storage == Storage::InstanceField;
    }
    case ExprKind::Field: {
      Field* f = static_cast<Field*>(place);
      return isStablePlace(f->object);
    }
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(place);
      return isStablePlace(i->object);
    }
    case ExprKind::Read:
      return isStablePlace(static_cast<Read*>(place)->place);
    case ExprKind::StringSlice:
      return true; // views of stable strings are stable (owner retained)
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// Lvalues.
// ---------------------------------------------------------------------------

Expr* Sema::checkLvalue(Expr* e) {
  switch (e->kind) {
    case ExprKind::DeclRef:
      if (!e->info.access.mayWritePlace) {
        error(diag::NotWritable, "binding is read-only and cannot be assigned (§7.2 [2])",
              e->span);
      }
      return e;
    case ExprKind::Name: {
      Expr* resolved = checkName(static_cast<Name*>(e), false);
      if (resolved->kind != ExprKind::DeclRef) {
        error(diag::NotLvalue, "expression is not an assignable place (§2.4 [1])", e->span);
        return resolved;
      }
      if (!resolved->info.access.mayWritePlace) {
        error(diag::NotWritable,
              "binding is read-only (const declaration, loop variable or read-only view); "
              "it cannot be assigned (§7.2 [2])",
              e->span);
      }
      if (!isStablePlace(resolved)) {
        error(diag::NotLvalue, "assignment targets must be stable places (§7.2 [1])", e->span);
      }
      return resolved;
    }
    case ExprKind::Field: {
      Field* f = static_cast<Field*>(e);
      Expr* resolved = checkField(f, false);
      if (resolved->info.category != Category::Place) {
        error(diag::NotLvalue, "'" + f->member + "' is not an assignable place", e->span);
        return resolved;
      }
      if (!resolved->info.access.mayWritePlace) {
        error(diag::NotWritable, "field is read-only in this context (§7.2 [2])", e->span);
      }
      if (!isStablePlace(resolved)) {
        error(diag::NotLvalue, "assignment targets must be stable places (§7.2 [1])", e->span);
      }
      return resolved;
    }
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(e);
      Expr* resolved = checkIndex(i, false);
      if (resolved->info.category != Category::Place) {
        error(diag::NotLvalue, "indexed location is not assignable", e->span);
        return resolved;
      }
      if (!resolved->info.access.mayWritePlace) {
        error(diag::NotWritable, "element is read-only (string bytes are immutable, §3.5 [1])",
              e->span);
      }
      if (!isStablePlace(resolved)) {
        error(diag::NotLvalue, "assignment targets must be stable places (§7.2 [1])", e->span);
      }
      return resolved;
    }
    default: {
      // Anything else: report but also run normal checking for cascades.
      checkExpr(e, false);
      error(diag::NotLvalue,
            "left-hand side must be an identifier, field access or array element (§2.4 [2])",
            e->span);
      return e;
    }
  }
}

// ---------------------------------------------------------------------------
// Names.
// ---------------------------------------------------------------------------

Expr* Sema::checkName(Name* name, bool valueContext) {
  (void)valueContext;
  ResolvedName r = resolveNameExpr(name->parts, name->span);
  switch (r.kind) {
    case ResolvedName::Var: {
      VarDecl* var = r.var;
      DeclRef* ref = ctx.make<DeclRef>();
      ref->kind = ExprKind::DeclRef;
      ref->var = var;
      ref->span = name->span;
      ref->info.type = var->type;
      ref->info.category = Category::Place;
      bool isClassLike = var->type && (var->type->isClass() || var->type->isString() ||
                                       var->type->isFixedArray() || var->type->isArrayParam());
      ref->info.access.mayRead = true;
      ref->info.access.mayWritePlace =
          var->binding == BindingMode::Value
              ? !var->bindingReadonly
              : !var->objectReadonly; // alias assignment writes the referent
      ref->info.access.mayMutateObject = isClassLike && !var->objectReadonly;
      ref->info.borrow = factForPlace(ref);
      return ref;
    }
    case ResolvedName::FuncGroup:
      error(diag::NotAValue,
            "'" + name->parts[0] + "' is a function; functions are not first-class "
            "values — call it instead (§3.1 [4])",
            name->span);
      return name;
    case ResolvedName::ClassT:
      error(diag::NotAValue,
            "class name '" + name->parts[0] +
                "' is not a value; construct with " + name->parts[0] + "(...) (§10.4 [2])",
            name->span);
      return name;
    case ResolvedName::AliasT:
      error(diag::NotAValue, "'" + name->parts[0] + "' is a type alias, not a value", name->span);
      return name;
    case ResolvedName::ModuleT:
      error(diag::NotAValue, "module name '" + name->parts[0] + "' is not a value", name->span);
      return name;
    case ResolvedName::NotFound:
    default:
      if (name->parts.size() == 1 && name->parts[0] == "self") {
        if (curClass_ && !curFunc_->isStatic) {
          VarDecl* self = curFunc_->selfParam;
          if (!self && curClass_->initializerSelf) self = curClass_->initializerSelf;
          if (self) {
            DeclRef* ref = ctx.make<DeclRef>();
            ref->kind = ExprKind::DeclRef;
            ref->var = self;
            ref->span = name->span;
            ref->info.type = self->type;
            ref->info.category = Category::Place;
            ref->info.access = {true, true, true};
            ref->info.borrow = factForPlace(ref);
            return ref;
          }
        }
        error(diag::UndeclaredName,
              "'self' is only available inside non-static member functions (§10.3 [4])",
              name->span);
        return name;
      }
      if (name->parts.size() == 1 && name->parts[0] == "super") {
        error(diag::Syntax, "'super' must be followed by '.member' (§10.5 [3])", name->span);
        return name;
      }
      error(diag::UndeclaredName,
            "undeclared name '" + name->parts[0] + "' (§2.1 [1])", name->span);
      return name;
  }
}

// ---------------------------------------------------------------------------
// Member access.
// ---------------------------------------------------------------------------

Expr* Sema::checkField(Field* field, bool valueContext) {
  (void)valueContext;
  // super.member: resolve against the base chain (§10.5 [3]).
  if (field->object && field->object->kind == ExprKind::Name) {
    Name* n = static_cast<Name*>(field->object);
    if (n->parts.size() == 1 && n->parts[0] == "super") {
      if (!curClass_ || !curClass_->base.decl) {
        error(diag::Syntax, "'super' requires an enclosing class with a base (§10.5 [3])",
              field->span);
        return field;
      }
      for (ClassDecl* c = curClass_->base.decl; c; c = c->base.decl) {
        for (Decl* m : c->members) {
          if (m->name != field->member) continue;
          if (m->kind == Decl::Kind::Var && m->var->storage == Storage::InstanceField) {
            if (!canAccessMember(m->visibility, c)) {
              error(diag::AccessDenied, "cannot access protected/private member '" +
                                            field->member + "' (§10.2)",
                    field->span);
            }
            Name* selfName = ctx.make<Name>();
            selfName->kind = ExprKind::Name;
            selfName->parts.push_back("self");
            selfName->span = field->object->span;
            Expr* selfRef = checkName(selfName, false);
            Field* out = ctx.make<Field>();
            out->kind = ExprKind::Field;
            out->object = derefToValue(selfRef);
            out->member = field->member;
            out->decl = m;
            out->viaSuper = true;
            out->span = field->span;
            VarDecl* f = m->var;
            out->info.type = f->type;
            out->info.category = Category::Place;
            out->info.access.mayRead = true;
            out->info.access.mayWritePlace = !f->objectReadonly && !f->bindingReadonly;
            out->info.access.mayMutateObject =
                (f->type->isClass() || f->type->isString() || f->type->isFixedArray()) &&
                !f->objectReadonly;
            out->info.borrow = factForPlace(out);
            return out;
          }
          if (m->kind == Decl::Kind::Func) {
            // super.method — handled at call sites; standalone use is an error.
            error(diag::NotAValue, "methods are not first-class values (§3.1 [4])", field->span);
            return field;
          }
        }
      }
      error(diag::UndeclaredName,
            "base class has no member '" + field->member + "'", field->span);
      return field;
    }
  }

  Expr* object = checkExpr(field->object, false);
  const Type* ot = object->info.type;
  if (!ot) {
    field->object = object;
    field->info.type = bty_.Void;
    field->info.category = Category::Void;
    return field;
  }

  if (ot->isClass()) {
    ClassDecl* klass = ot->classDecl;
    Decl* memberDecl = nullptr;
    for (ClassDecl* c = klass; c; c = c->base.decl) {
      for (Decl* m : c->members) {
        if (m->name == field->member) {
          memberDecl = m;
          break;
        }
      }
      if (memberDecl) break;
    }
    if (!memberDecl) {
      error(diag::UndeclaredName,
            "class '" + klass->decl->name + "' has no member '" + field->member + "'", field->span);
      return field;
    }
    if (!canAccessMember(memberDecl->visibility, memberDecl->ownerClass)) {
      error(diag::AccessDenied,
            "member '" + field->member + "' is not accessible here (§10.2)", field->span);
    }
    if (memberDecl->kind == Decl::Kind::Var) {
      if (memberDecl->var->storage == Storage::StaticField) {
        error(diag::Syntax, "static member '" + field->member +
                                "' must be accessed with '::' (§10.6 [1])",
              field->span);
      }
      VarDecl* f = memberDecl->var;
      Field* out = ctx.make<Field>();
      out->kind = ExprKind::Field;
      out->object = derefToValue(object);
      out->member = field->member;
      out->decl = memberDecl;
      out->span = field->span;
      out->info.type = f->type;
      out->info.category = Category::Place;
      out->info.access.mayRead = object->info.access.mayRead;
      out->info.access.mayWritePlace =
          object->info.access.mayMutateObject && !f->objectReadonly && !f->bindingReadonly;
      out->info.access.mayMutateObject =
          (f->type->isClass() || f->type->isString() || f->type->isFixedArray()) &&
          out->info.access.mayWritePlace;
      out->info.borrow = factForPlace(out);
      return out;
    }
    error(diag::NotAValue, "methods are not first-class values; call '" + field->member +
                               "(...)' (§3.1 [4])",
          field->span);
    return field;
  }

  if (ot->isString()) {
    if (field->member == "length") {
      // length property ≡ length() (§3.5 [1]); normalize to a builtin call.
      Expr* recv = object->info.category == Category::Place ? wrapRead(object) : object;
      Call* call = ctx.make<Call>();
      call->kind = ExprKind::Call;
      call->callee = makeStringLengthBuiltin();
      call->dispatch = DispatchKind::Builtin;
      call->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
      call->receiver = recv;
      call->receiverEffect = ParameterEffectKind::Read;
      call->span = field->span;
      call->info.type = bty_.Int;
      call->info.category = Category::Value;
      call->info.access = {true, false, false};
      recordedCalls_.push_back(call);
      return call;
    }
    error(diag::UndeclaredName,
          "string has no member '" + field->member + "' (§3.5 [1])", field->span);
    return field;
  }

  if (ot->isFixedArray() || ot->isArrayParam()) {
    if (field->member == "length") {
      Expr* recv = object->info.category == Category::Place ? wrapRead(object) : object;
      Call* call = ctx.make<Call>();
      call->kind = ExprKind::Call;
      call->callee = makeArrayLengthBuiltin();
      call->dispatch = DispatchKind::Builtin;
      call->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
      call->receiver = recv;
      call->receiverEffect = ParameterEffectKind::Read;
      call->span = field->span;
      call->info.type = bty_.Int;
      call->info.category = Category::Value;
      call->info.access = {true, false, false};
      recordedCalls_.push_back(call);
      return call;
    }
    error(diag::UndeclaredName, "arrays have no member '" + field->member + "' (§3.5 [2])",
          field->span);
    return field;
  }

  error(diag::TypeMismatch,
        "type " + ot->describe() + " has no members", field->span);
  return field;
}

FuncDecl* Sema::makeStringLengthBuiltin() {
  // Synthesized length builtins share the StringLength operation identity
  // (契约 §10.4).
  if (!stringLengthBuiltin_) {
    stringLengthBuiltin_ = makeSyntheticBuiltin("string.length", BuiltinOp::StringLength);
    stringLengthBuiltin_->result = {bty_.Int, ResultMode::Value};
    stringLengthBuiltin_->receiverEffect = ParameterEffectKind::Read;
  }
  return stringLengthBuiltin_;
}

FuncDecl* Sema::makeArrayLengthBuiltin() {
  if (!arrayLengthBuiltin_) {
    arrayLengthBuiltin_ = makeSyntheticBuiltin("array.length", BuiltinOp::ArrayLength);
    arrayLengthBuiltin_->result = {bty_.Int, ResultMode::Value};
    arrayLengthBuiltin_->receiverEffect = ParameterEffectKind::Read;
  }
  return arrayLengthBuiltin_;
}

} // namespace nova
