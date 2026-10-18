// Call sites, overload resolution, operators and control-flow expressions.
#include "nova/Sema/Sema.h"

#include <cstdio>
#include <algorithm>
#include <cmath>
#include <set>

namespace nova {

static bool arrayShapeCompatible(const Type* actual, const Type* formal);

// ---------------------------------------------------------------------------
// Overload resolution (§8.2 [2]).
// ---------------------------------------------------------------------------

FuncDecl* Sema::makeSyntheticBuiltin(const std::string& name, BuiltinOp op) {
  Decl* d = ctx.make<Decl>();
  d->kind = Decl::Kind::Func;
  d->name = name;
  d->span = SourceRange{uniFile_, 0, 0};
  d->module = uniModule_;
  d->visibility = Visibility::Public;
  FuncDecl* fn = ctx.make<FuncDecl>();
  fn->decl = d;
  d->func = fn;
  fn->builtin = op;
  fn->linkage = Linkage::ImportedNova;
  fn->resultTypeExplicit = true;
  uniModule_->decls.push_back(d);
  if (uniModule_->scope) uniModule_->scope->add(d);
  return fn;
}

int Sema::conversionCost(const Type* from, const Type* to, bool* exact, bool* upcast) const {
  *exact = false;
  *upcast = false;
  if (from == to) {
    *exact = true;
    return 0;
  }
  if ((from->isChar() || from->isInt()) && to->isInt()) return 1;
  if ((from->isChar() || from->isInt() || from->isFloat()) && to->isFloat()) {
    return from->isChar() ? 2 : 1;
  }
  if (from->isClass() && to->isClass() && classDerivesFrom(from->classDecl, to->classDecl)) {
    *upcast = true;
    return 1;
  }
  return -1; // not convertible
}

FuncDecl* Sema::resolveOverload(const std::string& name, const std::vector<FuncDecl*>& group,
                                const std::vector<Expr*>& args, SourceRange span,
                                Expr* receiver, std::vector<CallArg>* outArgs) {
  (void)receiver;
  (void)outArgs;
  std::vector<Candidate> candidates;
  for (FuncDecl* fn : group) {
    Candidate c;
    c.fn = fn;
    // Fixed parameters (variadic builtins are resolved directly, not here).
    if (args.size() != fn->params.size()) continue;
    bool ok = true;
    for (std::size_t i = 0; i < args.size(); ++i) {
      const Expr* arg = args[i];
      const Type* actual = arg->info.type;
      const Type* formal = fn->params[i]->type;
      if (!actual || !formal) {
        ok = false;
        break;
      }
      bool aliasFormal = fn->params[i]->binding != BindingMode::Value;
      if (aliasFormal) {
        // Alias parameters bind places (or existing borrows for read-only
        // views); no conversions apply (spec 7.1, contract 9.2).
        Category cat = arg->info.category;
        if (cat != Category::Place && cat != Category::Borrow &&
            fn->params[i]->binding != BindingMode::CallReadOnlyAlias) {
          ok = false;
          break;
        }
        if (formal->isArrayParam()) {
          if (!arrayShapeCompatible(actual, formal)) {
            ok = false;
            break;
          }
        } else if (actual != formal) {
          ok = false;
          break;
        }
        continue;
      }
      // Value parameter: borrowed views cannot bind as values.
      if (arg->info.category == Category::Borrow) {
        ok = false;
        break;
      }
      bool exact = false, upcast = false;
      int cost = conversionCost(actual, formal, &exact, &upcast);
      if (cost < 0) {
        ok = false;
        break;
      }
      if (!exact) c.promotions += cost;
      if (upcast) c.upcasts += 1;
    }
    if (!ok) continue;
    c.exact = c.promotions == 0 && c.upcasts == 0;
    c.bindable = true;
    candidates.push_back(c);
  }

  if (candidates.empty()) {
    std::string sigs;
    for (FuncDecl* fn : group) {
      sigs += "\n    " + fn->decl->name + "(";
      for (std::size_t i = 0; i < fn->params.size(); ++i) {
        if (i) sigs += ", ";
        sigs += fn->params[i]->type ? fn->params[i]->type->describe() : "?";
      }
      sigs += ")";
    }
    error(diag::OverloadNoMatch,
          "no overload of '" + name + "' matches the given arguments (§8.2 [2])" + sigs, span);
    return nullptr;
  }

  // Exact matches first.
  std::vector<Candidate> pool;
  for (const Candidate& c : candidates) {
    if (c.exact) pool.push_back(c);
  }
  if (pool.empty()) {
    int bestPromo = -1;
    for (const Candidate& c : candidates) {
      if (bestPromo < 0 || c.promotions < bestPromo) bestPromo = c.promotions;
    }
    for (const Candidate& c : candidates) {
      if (c.promotions == bestPromo) pool.push_back(c);
    }
  }
  if (pool.size() > 1) {
    // Ambiguity: prefer non-upcast candidates, then report NOVA-E-OVERLOAD.
    std::vector<Candidate> nonUp;
    for (const Candidate& c : pool) {
      if (c.upcasts == 0) nonUp.push_back(c);
    }
    if (!nonUp.empty()) pool = nonUp;
  }
  if (pool.size() > 1) {
    error(diag::OverloadNoMatch,
          "ambiguous call to '" + name + "': multiple overloads match equally (§8.2 [2])",
          span);
    return nullptr;
  }
  return pool.front().fn;
}

std::vector<FuncDecl*> Sema::collectMethodGroup(ClassDecl* staticType,
                                                const std::string& name) const {
  // Shadowing: the first chain level with the name forms the candidate set.
  for (ClassDecl* c = staticType; c; c = c->base.decl) {
    std::vector<FuncDecl*> group;
    for (Decl* m : c->members) {
      if (m->kind == Decl::Kind::Func && m->name == name) group.push_back(m->func);
    }
    if (!group.empty()) return group;
  }
  return {};
}

// ---------------------------------------------------------------------------
// Arguments.
// ---------------------------------------------------------------------------

static bool arrayShapeCompatible(const Type* actual, const Type* formal) {
  // Fixed array → array[T] / bare array parameter binding (契约 §4.4).
  if (!formal->isArrayParam()) return false;
  if (!formal->paramElem) return true; // bare accepts any fixed shape
  if (!actual->isFixedArray()) return actual->isArrayParam() && actual->paramElem == formal->paramElem;
  return actual->fixedElem == formal->paramElem;
}

static Expr* bindAliasArg(Sema& sema, AstContext& ctx, Expr* arg, BindingMode mode,
                          Scope* callScope, bool allowTemp) {
  if (arg->info.category == Category::Value) {
    if (!allowTemp) return nullptr;
    MaterializeTemp* mat = ctx.make<MaterializeTemp>();
    mat->kind = ExprKind::MaterializeTemp;
    mat->value = arg;
    mat->lifetimeScope = callScope;
    mat->span = arg->span;
    mat->info.type = arg->info.type;
    mat->info.category = Category::Place;
    mat->info.access = arg->info.access;
    mat->info.access.mayWritePlace = false;
    arg = mat;
  }
  BindRef* bind = ctx.make<BindRef>();
  bind->kind = ExprKind::BindRef;
  bind->place = arg;
  bind->mode = mode;
  bind->span = arg->span;
  bind->info.type = arg->info.type;
  bind->info.category = Category::Borrow;
  bind->info.access = arg->info.access;
  bind->info.borrow = sema.exposeFactForPlace(arg);
  return bind;
}

// ---------------------------------------------------------------------------
// Call sites.
// ---------------------------------------------------------------------------

Expr* Sema::checkExplicitConversion(CallSite* call, const std::string& typeKeyword) {
  if (call->args.size() != 1) {
    error(diag::CallArity, "explicit conversion '" + typeKeyword + "(...)' takes exactly one argument",
          call->span);
    return call;
  }
  Expr* operand = checkExpr(call->args[0], true);
  operand = derefToValue(operand);
  const Type* from = operand->info.type;
  if (!from) {
    return operand;
  }

  auto makeConvert = [&](ConversionKind kind, const Type* to) -> Convert* {
    Convert* c = ctx.make<Convert>();
    c->kind = ExprKind::Convert;
    c->convKind = kind;
    c->origin = ConversionOrigin::Explicit;
    c->operand = operand;
    c->span = call->span;
    c->info.type = to;
    c->info.category = Category::Value;
    c->info.access = {operand->info.access.mayRead, false, operand->info.access.mayMutateObject};
    c->info.completion = operand->info.completion;
    c->info.borrow = operand->info.borrow;
    return c;
  };

  if (typeKeyword == "int") {
    if (from->isChar()) return makeConvert(ConversionKind::CharToInt, bty_.Int);
    if (from->isFloat()) return makeConvert(ConversionKind::FloatToInt, bty_.Int);
    if (from->isInt()) return operand; // same-type conversion disappears
  } else if (typeKeyword == "char") {
    if (from->isInt()) return makeConvert(ConversionKind::IntToChar, bty_.Char);
    if (from->isFloat()) {
      // char(f) = char(int(f)) — two conversions (契约 §7.4).
      Convert* toInt = makeConvert(ConversionKind::FloatToInt, bty_.Int);
      Convert* toChar = ctx.make<Convert>();
      toChar->kind = ExprKind::Convert;
      toChar->convKind = ConversionKind::IntToChar;
      toChar->origin = ConversionOrigin::Explicit;
      toChar->operand = toInt;
      toChar->span = call->span;
      toChar->info.type = bty_.Char;
      toChar->info.category = Category::Value;
      toChar->info.access = {true, false, false};
      toChar->info.completion = toInt->info.completion;
      return toChar;
    }
    if (from->isChar()) return operand;
  } else if (typeKeyword == "float") {
    if (from->isInt()) {
      // float(i) loses precision for |i| > 2^24 (§3.6 [4], P06).
      if (operand->kind == ExprKind::IntLit) {
        std::int64_t v = static_cast<IntLit*>(operand)->value;
        if (v > (1 << 24) || v < -(1 << 24)) {
          note2(Severity::Warning, diag::FloatPrecision,
                "float(i) loses precision for |i| > 2^24 (§3.6 [4])", operand->span);
        }
      }
      return makeConvert(ConversionKind::IntToFloat, bty_.Float);
    }
    if (from->isFloat()) return operand;
  }
  error(diag::NoConversion,
        "no explicit conversion " + typeKeyword + "(" + from->describe() + ") exists (§3.6 [4])",
        call->span);
  return operand;
}

Expr* Sema::checkCallSite(CallSite* call, bool valueContext) {
  (void)valueContext;

  // Explicit conversion calls T(expr).
  if (call->callee->kind == ExprKind::Name) {
    Name* n = static_cast<Name*>(call->callee);
    if (n->parts.size() == 1) {
      const std::string& p = n->parts[0];
      if (p == "int" || p == "char" || p == "float") {
        return checkExplicitConversion(call, p);
      }
    }
  }

  // Member calls: obj.method(...), super.method(...), s.format(...).
  if (call->callee->kind == ExprKind::Field) {
    Field* f = static_cast<Field*>(call->callee);

    // super.__constructor__(...): dispatch Super.
    bool viaSuper = false;
    if (f->object && f->object->kind == ExprKind::Name) {
      Name* n = static_cast<Name*>(f->object);
      viaSuper = n->parts.size() == 1 && n->parts[0] == "super";
    }

    // Determine receiver expression; format keeps the place (§9.4).
    Expr* object = nullptr;
    if (viaSuper) {
      Name* selfName = ctx.make<Name>();
      selfName->kind = ExprKind::Name;
      selfName->parts.push_back("self");
      selfName->span = f->object->span;
      object = checkName(selfName, false);
    } else {
      object = checkExpr(f->object, false);
    }
    const Type* ot = object->info.type;

    if (ot && ot->isString() && f->member == "format") {
      if (object->info.category != Category::Place || !object->info.access.mayWritePlace) {
        error(diag::TypeMismatch,
              "string.format receiver must be a writable string slot (uninitialized or "
              "empty; one-time initialization write, §3.5 [1])",
              object->span);
      }
      Call* c = ctx.make<Call>();
      c->kind = ExprKind::Call;
      c->callee = makeFormatBuiltin();
      c->dispatch = DispatchKind::Builtin;
      c->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
      c->receiver = object; // Place, not read (契约 §9.4)
      c->receiverEffect = ParameterEffectKind::InitializeOnNormalReturn;
      c->span = call->span;
      // fmt fixed parameter + typed variadic tail.
      if (call->args.empty()) {
        error(diag::CallArity, "format requires a format string argument", call->span);
      }
      Expr* fmt = checkExpr(call->args[0], true);
      fmt = derefToValue(fmt);
      if (!fmt->info.type->isString()) {
        error(diag::TypeMismatch, "format string must be a string", fmt->span);
      }
      CallArg fmtArg;
      if (fmt->info.category == Category::Value && !isStablePlace(fmt)) {
        fmtArg.expression = bindAliasArg(*this, ctx, fmt, BindingMode::CallReadOnlyAlias,
                                         c->callScope, true);
      } else {
        fmtArg.expression = bindAliasArg(*this, ctx, fmt, BindingMode::CallReadOnlyAlias,
                                         c->callScope, true);
      }
      fmtArg.binding = BindingMode::CallReadOnlyAlias;
      fmtArg.effect = ParameterEffectKind::Read;
      c->args.push_back(fmtArg);
      for (std::size_t i = 1; i < call->args.size(); ++i) {
        Expr* a = checkExpr(call->args[i], true);
        a = derefToValue(a);
        CallArg ca;
        ca.expression = a;
        ca.binding = BindingMode::Value;
        ca.effect = ParameterEffectKind::Read;
        c->args.push_back(ca);
        if (a->info.completion == Completion::NoNormalCompletion) {
          c->info.completion = Completion::NoNormalCompletion;
        }
      }
      c->hasVariadicTail = true;
      c->info.type = bty_.Void;
      c->info.category = Category::Void;
      c->info.access = {false, false, false};
      recordedCalls_.push_back(c);
      return c;
    }

    if (ot && (ot->isString() || ot->isFixedArray() || ot->isArrayParam()) &&
        f->member == "length" && call->args.empty()) {
      return checkField(f, false);
    }

    if (!ot || !ot->isClass()) {
      error(diag::TypeMismatch,
            "member access requires a class object, got " +
                (ot ? ot->describe() : std::string("unknown")),
            f->span);
      return call;
    }

    ClassDecl* dispatchClass = viaSuper && curClass_ && curClass_->base.decl
                                   ? curClass_->base.decl
                                   : ot->classDecl;
    std::vector<FuncDecl*> group = collectMethodGroup(dispatchClass, f->member);
    if (group.empty()) {
      error(diag::UndeclaredName,
            "class '" + ot->classDecl->decl->name + "' has no member function '" + f->member + "'",
            f->span);
      return call;
    }
    if (group[0]->isStatic) {
      error(diag::Syntax, "static member '" + f->member + "' must be called via the class "
                          "name with '::' (§10.6 [1])",
            f->span);
      return call;
    }

    // Check the receiver first, then the arguments (§9.1).
    Expr* receiver = derefToValue(object);
    std::vector<Expr*> argExprs;
    for (Expr* a : call->args) {
      argExprs.push_back(a); // checked after overload selection below
    }
    // Pre-type arguments for overload resolution (cheap approach: check now).
    std::vector<Expr*> checkedArgs;
    for (Expr* a : argExprs) {
      checkedArgs.push_back(checkExpr(a, true));
    }
    FuncDecl* target = resolveOverload(f->member, group, checkedArgs, f->span, receiver, nullptr);
    if (!target) {
      call->info.type = bty_.Void;
      call->info.category = Category::Void;
      return call;
    }

    Call* c = ctx.make<Call>();
    c->kind = ExprKind::Call;
    c->callee = target;
    c->dispatch = viaSuper ? DispatchKind::Super
                           : (target->decl->visibility == Visibility::Private
                                  ? DispatchKind::Direct
                                  : DispatchKind::Virtual);
    c->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
    c->receiver = receiver;
    c->receiverEffect = ParameterEffectKind::Read; // patched from summary later
    for (std::size_t i = 0; i < checkedArgs.size(); ++i) {
      CallArg ca = makeCallArg(checkedArgs[i], target->params[i], c->callScope);
      c->args.push_back(ca);
    }
    c->span = call->span;
    finishCallInfo(c, target);
    recordedCalls_.push_back(c);
    return c;
  }

  // Plain name calls (incl. qualified names and builtins).
  if (call->callee->kind != ExprKind::Name) {
    error(diag::Syntax, "expression is not callable", call->span);
    return call;
  }
  Name* n = static_cast<Name*>(call->callee);
  ResolvedName r = resolveNameExpr(n->parts, n->span);

  if (r.kind == ResolvedName::ClassT) {
    return checkConstruct(r.klass, call);
  }
  if (r.kind == ResolvedName::Var && curModule_) {
    std::vector<FuncDecl*> functions;
    for (Decl* d : curModule_->scope->find(n->parts[0])) {
      if (d->kind == Decl::Kind::Func) functions.push_back(d->func);
    }
    if (!functions.empty()) {
      r.kind = ResolvedName::FuncGroup;
      r.funcs = std::move(functions);
    }
  }
  if (r.kind != ResolvedName::FuncGroup) {
    error(diag::NotAValue, "'" + n->parts[0] + "' is not a function", n->span);
    return call;
  }

  FuncDecl* single = r.funcs.front();
  if (r.funcs.size() == 1 && single->builtin != BuiltinOp::None) {
    return checkBuiltinCall(call, single);
  }

  std::vector<Expr*> checkedArgs;
  for (Expr* a : call->args) {
    checkedArgs.push_back(checkExpr(a, true));
  }
  FuncDecl* target = resolveOverload(n->parts[0], r.funcs, checkedArgs, call->span, nullptr, nullptr);
  if (!target) {
    call->info.type = bty_.Void;
    call->info.category = Category::Void;
    return call; // diagnostics already reported
  }
  Call* c = ctx.make<Call>();
  c->kind = ExprKind::Call;
  c->callee = target;
  c->dispatch = target->builtin != BuiltinOp::None ? DispatchKind::Builtin : DispatchKind::Direct;
  c->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
  for (std::size_t i = 0; i < checkedArgs.size(); ++i) {
    CallArg ca = makeCallArg(checkedArgs[i], target->params[i], c->callScope);
    c->args.push_back(ca);
  }
  c->span = call->span;
  finishCallInfo(c, target);
  recordedCalls_.push_back(c);
  return c;
}

Call* Sema::checkBuiltinCall(CallSite* call, FuncDecl* builtin) {
  Call* c = ctx.make<Call>();
  c->kind = ExprKind::Call;
  c->callee = builtin;
  c->dispatch = DispatchKind::Builtin;
  c->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
  c->span = call->span;

  switch (builtin->builtin) {
    case BuiltinOp::Print:
    case BuiltinOp::Println: {
      if (call->args.empty()) {
        error(diag::CallArity, std::string(builtin == uniPrint_ ? "print" : "println") +
                                   " requires a format string (§11.5 [2])",
              call->span);
      }
      for (std::size_t i = 0; i < call->args.size(); ++i) {
        Expr* a = checkExpr(call->args[i], true);
        a = derefToValue(a);
        CallArg ca;
        if (i == 0) {
          if (!a->info.type->isString()) {
            error(diag::TypeMismatch, "format string must be a string", a->span);
          }
          ca.expression = bindAliasArg(*this, ctx, a, BindingMode::CallReadOnlyAlias,
                                       c->callScope, true);
          ca.binding = BindingMode::CallReadOnlyAlias;
          ca.effect = ParameterEffectKind::Read;
        } else {
          ca.expression = a;
          ca.binding = BindingMode::Value;
          ca.effect = ParameterEffectKind::Read;
        }
        c->args.push_back(ca);
        if (a->info.completion == Completion::NoNormalCompletion) {
          c->info.completion = Completion::NoNormalCompletion;
        }
      }
      c->hasVariadicTail = true;
      break;
    }
    case BuiltinOp::Input: {
      if (call->args.empty()) {
        error(diag::CallArity, "input requires at least one target (§11.5 [2])", call->span);
      }
      for (Expr* a : call->args) {
        Expr* place = checkLvalue(a);
        CallArg ca;
        ca.expression = bindAliasArg(*this, ctx, place, BindingMode::MutableAlias,
                                     c->callScope, false);
        ca.binding = BindingMode::MutableAlias;
        ca.effect = ParameterEffectKind::InitializeOnNormalReturn;
        c->args.push_back(ca);
      }
      c->hasVariadicTail = true;
      break;
    }
    case BuiltinOp::ProcessExit: {
      if (call->args.size() != 1) {
        error(diag::CallArity, "exit takes exactly one int argument (§11.5 [2])", call->span);
      }
      if (!call->args.empty()) {
        Expr* a = checkExprWithTarget(call->args[0], bty_.Int, true);
        a = derefToValue(a);
        CallArg ca;
        ca.expression = a;
        ca.binding = BindingMode::Value;
        ca.effect = ParameterEffectKind::Read;
        c->args.push_back(ca);
      }
      break;
    }
    default:
      break;
  }

  c->info.type = bty_.Void;
  c->info.category = Category::Void;
  c->info.access = {false, false, false};
  if (builtin->builtin == BuiltinOp::ProcessExit) {
    c->info.completion = Completion::NoNormalCompletion; // no normal path (契约 §9.6)
  }
  recordedCalls_.push_back(c);
  return c;
}

Expr* Sema::checkConstruct(ClassDecl* klass, CallSite* call) {
  FuncDecl* ctor = nullptr;
  std::vector<Expr*> checkedArgs;
  for (Expr* a : call->args) {
    checkedArgs.push_back(checkExpr(a, true));
  }
  if (call->args.empty()) {
    ensureDefaultConstructor(klass);
    ctor = klass->synthesizedCtor;
    if (!ctor) ctor = findNoArgConstructor(klass);
    if (!ctor) {
      error(diag::OverloadNoMatch,
            "class '" + klass->decl->name + "' has no accessible no-argument constructor", call->span);
      return call;
    }
  } else {
    std::vector<FuncDecl*> ctors;
    for (Decl* m : klass->members) {
      if (m->kind == Decl::Kind::Func && m->func->isConstructor) ctors.push_back(m->func);
    }
    ctor = resolveOverload(klass->decl->name, ctors, checkedArgs, call->span, nullptr, nullptr);
    if (!ctor) {
      call->info.type = bty_.Void;
      call->info.category = Category::Void;
      return call;
    }
  }

  Construct* c = ctx.make<Construct>();
  c->kind = ExprKind::Construct;
  c->klass = klass;
  c->ctor = ctor;
  c->callScope = makeScope(ScopeKind::FullExpression, curScope_, curModule_);
  c->span = call->span;
  for (std::size_t i = 0; i < checkedArgs.size(); ++i) {
    CallArg ca = makeCallArg(checkedArgs[i], ctor->params[i], c->callScope);
    c->args.push_back(ca);
  }
  c->info.type = pool_.classType(klass);
  c->info.category = Category::Value;
  c->info.access = {true, false, true};
  Completion completion = Completion::MayComplete;
  for (const CallArg& ca : c->args) {
    if (ca.expression->info.completion == Completion::NoNormalCompletion) {
      completion = Completion::NoNormalCompletion;
    }
  }
  c->info.completion = completion;
  stats_.classes++;
  return c;
}

void Sema::finishCallInfo(Call* c, FuncDecl* target) {
  if ((target->isAsync() || target->isGenerator()) &&
      (!curFunc_ || curFunc_->execution == ExecutionKind::Sync)) {
    error(diag::AsyncRule,
          "synchronous functions must not call async functions (§12.2 [6])", c->span);
  }
  if (target->isAsync()) {
    c->taskOwner = curTaskOwnerScope_;
    c->info.type = pool_.taskType(target, target->result.type);
    c->info.category = Category::Value;
  } else if (target->isGenerator()) {
    c->taskOwner = curTaskOwnerScope_;
    c->info.type = pool_.streamType(target, target->result.type);
    c->info.category = Category::Value;
  } else if (target->result.mode != ResultMode::Value) {
    c->info.type = target->result.type;
    c->info.category = Category::Borrow;
    // Source fact is patched once summaries exist (recordedCalls_).
  } else {
    c->info.type = target->result.type;
    c->info.category = target->result.type->isVoid() ? Category::Void : Category::Value;
  }
  c->info.access.mayRead = true;
  c->info.access.mayMutateObject =
      c->info.type && (c->info.type->isClass() || c->info.type->isString() ||
                       c->info.type->isFixedArray());
  c->info.completion = Completion::MayComplete;
  for (const CallArg& ca : c->args) {
    if (ca.expression && ca.expression->info.completion == Completion::NoNormalCompletion) {
      c->info.completion = Completion::NoNormalCompletion;
    }
  }
  if (c->receiver && c->receiver->info.completion == Completion::NoNormalCompletion) {
    c->info.completion = Completion::NoNormalCompletion;
  }
}

CallArg Sema::makeCallArg(Expr* arg, VarDecl* param, Scope* callScope) {
  CallArg ca;
  if (param->binding == BindingMode::Value) {
    // Value parameter: read the place, then apply exact/promotion/upcast
    // conversion (§3.6 [1], 契约 §9.2).
    Expr* value = derefToValue(arg);
    const Type* formal = param->type;
    if (formal->isArrayParam()) {
      if (!arrayShapeCompatible(value->info.type, formal)) {
        error(diag::ArrayShape,
              "array shape " + value->info.type->describe() +
                  " cannot bind erased-shape parameter " + formal->describe(),
              arg->span);
      }
    } else if (value->info.type != formal) {
      bool exact = false, upcast = false;
      int cost = conversionCost(value->info.type, formal, &exact, &upcast);
      if (cost < 0) {
        error(diag::TypeMismatch,
              "cannot convert argument " + value->info.type->describe() + " to " +
                  formal->describe(),
              arg->span);
      } else {
        value = insertConversion(value, formal, ConversionOrigin::Implicit);
      }
    }
    ca.expression = value;
    ca.binding = BindingMode::Value;
    ca.effect = ParameterEffectKind::Read;
    return ca;
  }

  const bool allowTemp = param->binding == BindingMode::CallReadOnlyAlias;
  if (arg->info.category != Category::Place && arg->info.category != Category::Borrow &&
      !allowTemp) {
    error(diag::NotLvalue,
          "reference parameters require a place; only '&T const' accepts literals or "
          "temporaries (§7.1 [3])",
          arg->span);
    ca.expression = arg;
    ca.binding = param->binding;
    ca.effect = ParameterEffectKind::Read;
    return ca;
  }

  const Type* formal = param->type;
  if (formal->isArrayParam()) {
    if (!arrayShapeCompatible(arg->info.type, formal)) {
      error(diag::ArrayShape,
            "array shape " + arg->info.type->describe() +
                " cannot bind erased-shape parameter " + formal->describe(),
            arg->span);
    }
  } else if (arg->info.type != formal) {
    error(diag::TypeMismatch,
          "reference binding requires identical types: " + arg->info.type->describe() +
              " vs " + formal->describe(),
          arg->span);
  }

  // An existing read-only view can be passed directly as a legal Borrow
  // without re-binding (契约 §9.2/§17.6).
  if (arg->info.category == Category::Borrow &&
      param->binding == BindingMode::ReadOnlyAlias) {
    ca.expression = arg;
    ca.binding = BindingMode::ReadOnlyAlias;
    ca.effect = ParameterEffectKind::Read;
    return ca;
  }

  if (param->binding == BindingMode::MutableAlias) {
    if (!arg->info.access.mayWritePlace) {
      error(diag::BorrowMode, "'&T' parameters require a writable stable place (§7.1)",
            arg->span);
    }
    if (!isStablePlace(arg)) {
      error(diag::BorrowLifetime, "'&T' parameters require a stable place (§7.1)", arg->span);
    }
  } else if (param->binding == BindingMode::ReadOnlyAlias) {
    if (!isStablePlace(arg)) {
      error(diag::BorrowLifetime, "'const &T' parameters require a stable place (§7.1)",
            arg->span);
    }
  }

  ca.expression = bindAliasArg(*this, ctx, arg, param->binding, callScope, allowTemp);
  if (!ca.expression) {
    error(diag::BorrowMode,
          "literals and temporaries can only bind to '&T const' parameters (§7.1 [3])",
          arg->span);
    ca.expression = arg;
  }
  ca.binding = param->binding;
  ca.effect = ParameterEffectKind::Read;
  return ca;
}

FuncDecl* Sema::makeFormatBuiltin() {
  if (!formatBuiltin_) {
    formatBuiltin_ = makeSyntheticBuiltin("string.format", BuiltinOp::Format);
    formatBuiltin_->result = {bty_.Void, ResultMode::Value};
    formatBuiltin_->hasTypedVariadicTail = true;
    formatBuiltin_->receiverEffect = ParameterEffectKind::InitializeOnNormalReturn;
  }
  return formatBuiltin_;
}

} // namespace nova
