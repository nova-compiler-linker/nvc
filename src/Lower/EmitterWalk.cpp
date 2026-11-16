// Phase B/C of contract emission: expression/statement walk, table filling.
//
// Naming: contract types are referenced through the alias `cu` because the
// frontend enums share names with the contract enums (intentional 1:1 mapping).
#include "nova/Lower/Emitter.h"

#include <cassert>

namespace nova {

namespace cu = nova::ast::v1;

// --- enum mappings -----------------------------------------------------------

cu::BindingMode ContractEmitter::mapBinding(BindingMode m) {
  switch (m) {
    case BindingMode::Value: return cu::BindingMode::Value;
    case BindingMode::MutableAlias: return cu::BindingMode::MutableAlias;
    case BindingMode::ReadOnlyAlias: return cu::BindingMode::ReadOnlyAlias;
    case BindingMode::CallReadOnlyAlias: return cu::BindingMode::CallReadOnlyAlias;
  }
  return cu::BindingMode::Value;
}

cu::ResultMode ContractEmitter::mapResult(ResultMode m) {
  switch (m) {
    case ResultMode::Value: return cu::ResultMode::Value;
    case ResultMode::MutableBorrow: return cu::ResultMode::MutableBorrow;
    case ResultMode::ReadOnlyBorrow: return cu::ResultMode::ReadOnlyBorrow;
  }
  return cu::ResultMode::Value;
}

cu::Visibility ContractEmitter::mapVisibility(Visibility v) {
  switch (v) {
    case Visibility::Public: return cu::Visibility::Public;
    case Visibility::Protected: return cu::Visibility::Protected;
    case Visibility::Private: return cu::Visibility::Private;
  }
  return cu::Visibility::Private;
}

cu::Storage ContractEmitter::mapStorage(Storage s) {
  switch (s) {
    case Storage::Parameter: return cu::Storage::Parameter;
    case Storage::Local: return cu::Storage::Local;
    case Storage::InstanceField: return cu::Storage::InstanceField;
    case Storage::StaticField: return cu::Storage::StaticField;
    case Storage::GlobalConstant: return cu::Storage::GlobalConstant;
  }
  return cu::Storage::Local;
}

cu::ParameterRole ContractEmitter::mapParamRole(ParameterRole r) {
  return r == ParameterRole::Self ? cu::ParameterRole::Self : cu::ParameterRole::User;
}

cu::ExecutionKind ContractEmitter::mapExecution(ExecutionKind e) {
  switch (e) {
    case ExecutionKind::Sync: return cu::ExecutionKind::Sync;
    case ExecutionKind::Async: return cu::ExecutionKind::Async;
    case ExecutionKind::Generator: return cu::ExecutionKind::Generator;
  }
  return cu::ExecutionKind::Sync;
}

cu::Linkage ContractEmitter::mapLinkage(Linkage l) {
  switch (l) {
    case Linkage::Internal: return cu::Linkage::Internal;
    case Linkage::Exported: return cu::Linkage::Exported;
    case Linkage::ImportedNova: return cu::Linkage::ImportedNova;
    case Linkage::ImportedNative: return cu::Linkage::ImportedNative;
  }
  return cu::Linkage::Internal;
}

cu::BuiltinOperation ContractEmitter::mapBuiltin(BuiltinOp b) {
  switch (b) {
    case BuiltinOp::None: return cu::BuiltinOperation::None;
    case BuiltinOp::Input: return cu::BuiltinOperation::Input;
    case BuiltinOp::Print: return cu::BuiltinOperation::Print;
    case BuiltinOp::Println: return cu::BuiltinOperation::Println;
    case BuiltinOp::Format: return cu::BuiltinOperation::Format;
    case BuiltinOp::ArrayLength: return cu::BuiltinOperation::ArrayLength;
    case BuiltinOp::StringLength: return cu::BuiltinOperation::StringLength;
    case BuiltinOp::ProcessExit: return cu::BuiltinOperation::ProcessExit;
  }
  return cu::BuiltinOperation::None;
}

cu::DispatchKind ContractEmitter::mapDispatch(DispatchKind d) {
  switch (d) {
    case DispatchKind::Direct: return cu::DispatchKind::Direct;
    case DispatchKind::Virtual: return cu::DispatchKind::Virtual;
    case DispatchKind::Super: return cu::DispatchKind::Super;
    case DispatchKind::Builtin: return cu::DispatchKind::Builtin;
  }
  return cu::DispatchKind::Direct;
}

cu::ParameterEffectKind ContractEmitter::mapEffect(ParameterEffectKind e) {
  switch (e) {
    case ParameterEffectKind::None: return cu::ParameterEffectKind::None;
    case ParameterEffectKind::Read: return cu::ParameterEffectKind::Read;
    case ParameterEffectKind::Write: return cu::ParameterEffectKind::Write;
    case ParameterEffectKind::ReadWrite: return cu::ParameterEffectKind::ReadWrite;
    case ParameterEffectKind::InitializeOnNormalReturn:
      return cu::ParameterEffectKind::InitializeOnNormalReturn;
    case ParameterEffectKind::InitializeOnTrueReturn:
      return cu::ParameterEffectKind::InitializeOnTrueReturn;
  }
  return cu::ParameterEffectKind::None;
}

cu::Category ContractEmitter::mapCategory(Category c) {
  switch (c) {
    case Category::Value: return cu::Category::Value;
    case Category::Place: return cu::Category::Place;
    case Category::Borrow: return cu::Category::Borrow;
    case Category::Void: return cu::Category::Void;
  }
  return cu::Category::Void;
}

cu::BorrowOriginKind ContractEmitter::mapBorrowOrigin(BorrowOrigin o) {
  switch (o) {
    case BorrowOrigin::LocalSlot: return cu::BorrowOriginKind::LocalSlot;
    case BorrowOrigin::ParameterSlot: return cu::BorrowOriginKind::ParameterSlot;
    case BorrowOrigin::ParameterBorrow: return cu::BorrowOriginKind::ParameterBorrow;
    case BorrowOrigin::StaticStorage: return cu::BorrowOriginKind::StaticStorage;
    case BorrowOrigin::HeapInterior: return cu::BorrowOriginKind::HeapInterior;
    case BorrowOrigin::View: return cu::BorrowOriginKind::View;
  }
  return cu::BorrowOriginKind::LocalSlot;
}

cu::LifetimeCheck ContractEmitter::mapLifetimeCheck(LifetimeCheck c) {
  return c == LifetimeCheck::RequiresRuntimeValidation
             ? cu::LifetimeCheck::RequiresRuntimeValidation
             : cu::LifetimeCheck::ProvenStatic;
}

cu::IterableKind ContractEmitter::mapIterable(IterableKind k) {
  switch (k) {
    case IterableKind::Array: return cu::IterableKind::Array;
    case IterableKind::String: return cu::IterableKind::String;
    case IterableKind::StringSlice: return cu::IterableKind::StringSlice;
    case IterableKind::Stream: return cu::IterableKind::Stream;
  }
  return cu::IterableKind::Array;
}

static cu::UnaryOp mapUnary(UnaryOpK op) {
  switch (op) {
    case UnaryOpK::Plus: return cu::UnaryOp::Plus;
    case UnaryOpK::Negate: return cu::UnaryOp::Negate;
    case UnaryOpK::Not: return cu::UnaryOp::Not;
  }
  return cu::UnaryOp::Plus;
}

static cu::BinaryOp mapBinary(BinaryOpK op) {
  switch (op) {
    case BinaryOpK::Add: return cu::BinaryOp::Add;
    case BinaryOpK::Subtract: return cu::BinaryOp::Subtract;
    case BinaryOpK::Multiply: return cu::BinaryOp::Multiply;
    case BinaryOpK::Divide: return cu::BinaryOp::Divide;
    case BinaryOpK::Remainder: return cu::BinaryOp::Remainder;
    case BinaryOpK::Less: return cu::BinaryOp::Less;
    case BinaryOpK::Greater: return cu::BinaryOp::Greater;
    case BinaryOpK::LessEqual: return cu::BinaryOp::LessEqual;
    case BinaryOpK::GreaterEqual: return cu::BinaryOp::GreaterEqual;
    case BinaryOpK::Equal: return cu::BinaryOp::Equal;
    case BinaryOpK::NotEqual: return cu::BinaryOp::NotEqual;
    case BinaryOpK::And: return cu::BinaryOp::And;
    case BinaryOpK::Or: return cu::BinaryOp::Or;
    case BinaryOpK::Xor: return cu::BinaryOp::Xor;
  }
  return cu::BinaryOp::Add;
}

static cu::ConversionKind mapConversion(ConversionKind k) {
  switch (k) {
    case ConversionKind::CharToInt: return cu::ConversionKind::CharToInt;
    case ConversionKind::IntToFloat: return cu::ConversionKind::IntToFloat;
    case ConversionKind::FloatToInt: return cu::ConversionKind::FloatToInt;
    case ConversionKind::IntToChar: return cu::ConversionKind::IntToChar;
    case ConversionKind::DerivedToBase: return cu::ConversionKind::DerivedToBase;
  }
  return cu::ConversionKind::CharToInt;
}

static cu::Completion mapCompletion(Completion c) {
  return c == Completion::NoNormalCompletion ? cu::Completion::NoNormalCompletion
                                             : cu::Completion::MayComplete;
}

// --- expressions --------------------------------------------------------------

std::uint32_t ContractEmitter::emitExpr(Expr* e) {
  if (!e) return 0;
  auto it = exprIds_.find(e);
  if (it != exprIds_.end()) return it->second;

  cu::Expr rec;
  rec.node = header(e->span, e->synthesized);
  rec.info.type = cu::TypeId{typeId(e->info.type)};
  rec.info.category = mapCategory(e->info.category);
  rec.info.access.may_read = e->info.access.mayRead;
  rec.info.access.may_write_place = e->info.access.mayWritePlace;
  rec.info.access.may_mutate_object = e->info.access.mayMutateObject;
  rec.info.completion = mapCompletion(e->info.completion);
  if (e->info.borrow) rec.info.borrow = cu::BorrowId{borrowId(e->info.borrow)};

  switch (e->kind) {
    case ExprKind::BoolLit:
      rec.payload = cu::BoolLiteral{static_cast<BoolLit*>(e)->value};
      break;
    case ExprKind::CharLit:
      rec.payload = cu::CharLiteral{static_cast<CharLit*>(e)->value};
      break;
    case ExprKind::IntLit:
      rec.payload = cu::IntLiteral{static_cast<IntLit*>(e)->value};
      break;
    case ExprKind::FloatLit:
      rec.payload = cu::FloatLiteral{static_cast<FloatLit*>(e)->bits};
      break;
    case ExprKind::StringLit:
      rec.payload = cu::StringLiteral{static_cast<StringLit*>(e)->bytes};
      break;
    case ExprKind::NoneLit:
      rec.payload = cu::NoneLiteral{};
      break;
    case ExprKind::ArrayLit: {
      ArrayLit* lit = static_cast<ArrayLit*>(e);
      cu::ArrayLiteral a;
      for (Expr* el : lit->elements) a.elements.push_back(cu::ExprId{emitExpr(el)});
      rec.payload = std::move(a);
      break;
    }
    case ExprKind::DeclRef: {
      DeclRef* ref = static_cast<DeclRef*>(e);
      cu::DeclRefExpr r;
      r.declaration = cu::DeclId{declId(ref->var->decl)};
      rec.payload = r;
      break;
    }
    case ExprKind::Read: {
      cu::ReadExpr r;
      r.place = cu::ExprId{emitExpr(static_cast<Read*>(e)->place)};
      rec.payload = r;
      break;
    }
    case ExprKind::Unary: {
      Unary* u = static_cast<Unary*>(e);
      cu::UnaryExpr r;
      r.op = mapUnary(u->op);
      r.operand = cu::ExprId{emitExpr(u->operand)};
      rec.payload = r;
      break;
    }
    case ExprKind::Binary: {
      Binary* b = static_cast<Binary*>(e);
      cu::BinaryExpr r;
      r.op = mapBinary(b->op);
      r.left = cu::ExprId{emitExpr(b->lhs)};
      r.right = cu::ExprId{emitExpr(b->rhs)};
      rec.payload = r;
      break;
    }
    case ExprKind::Convert: {
      Convert* c = static_cast<Convert*>(e);
      cu::ConvertExpr r;
      r.kind = mapConversion(c->convKind);
      r.origin = c->origin == ConversionOrigin::Explicit ? cu::ConversionOrigin::Explicit
                                                         : cu::ConversionOrigin::Implicit;
      r.operand = cu::ExprId{emitExpr(c->operand)};
      rec.payload = r;
      break;
    }
    case ExprKind::MaterializeTemp: {
      MaterializeTemp* m = static_cast<MaterializeTemp*>(e);
      cu::MaterializeTemporaryExpr r;
      r.value = cu::ExprId{emitExpr(m->value)};
      r.lifetime_scope = cu::ScopeId{scopeId(m->lifetimeScope)};
      rec.payload = r;
      break;
    }
    case ExprKind::BindRef: {
      BindRef* b = static_cast<BindRef*>(e);
      cu::BindReferenceExpr r;
      r.place = cu::ExprId{emitExpr(b->place)};
      r.mode = mapBinding(b->mode);
      rec.payload = r;
      break;
    }
    case ExprKind::Assign: {
      Assign* a = static_cast<Assign*>(e);
      cu::AssignExpr r;
      r.target = cu::ExprId{emitExpr(a->target)};
      r.value = cu::ExprId{emitExpr(a->value)};
      rec.payload = r;
      break;
    }
    case ExprKind::MultiAssign: {
      MultiAssign* m = static_cast<MultiAssign*>(e);
      cu::MultiAssignExpr r;
      for (Expr* t : m->targets) r.targets.push_back(cu::ExprId{emitExpr(t)});
      for (Expr* v : m->values) r.values.push_back(cu::ExprId{emitExpr(v)});
      rec.payload = r;
      break;
    }
    case ExprKind::Call: {
      Call* c = static_cast<Call*>(e);
      cu::CallExpr r;
      r.callee = cu::DeclId{declId(c->callee->decl)};
      r.dispatch = mapDispatch(c->dispatch);
      r.call_scope = cu::ScopeId{scopeId(c->callScope)};
      if (c->receiver) r.receiver = cu::ExprId{emitExpr(c->receiver)};
      r.receiver_effect = mapEffect(c->receiverEffect);
      for (const CallArg& ca : c->args) {
        cu::CallArgument arg;
        arg.expression = cu::ExprId{emitExpr(ca.expression)};
        arg.binding = mapBinding(ca.binding);
        arg.effect = mapEffect(ca.effect);
        r.arguments.push_back(arg);
      }
      if (c->taskOwner) r.task_owner = cu::ScopeId{scopeId(c->taskOwner)};
      rec.payload = r;
      break;
    }
    case ExprKind::Construct: {
      Construct* c = static_cast<Construct*>(e);
      cu::ConstructExpr r;
      r.class_decl = cu::DeclId{declId(c->klass->decl)};
      r.constructor = cu::DeclId{declId(c->ctor->decl)};
      r.call_scope = cu::ScopeId{scopeId(c->callScope)};
      for (const CallArg& ca : c->args) {
        cu::CallArgument arg;
        arg.expression = cu::ExprId{emitExpr(ca.expression)};
        arg.binding = mapBinding(ca.binding);
        arg.effect = mapEffect(ca.effect);
        r.arguments.push_back(arg);
      }
      rec.payload = r;
      break;
    }
    case ExprKind::Field: {
      Field* f = static_cast<Field*>(e);
      cu::FieldExpr r;
      r.object = cu::ExprId{emitExpr(f->object)};
      r.field = cu::DeclId{declId(f->decl)};
      rec.payload = r;
      break;
    }
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(e);
      cu::IndexExpr r;
      r.object = cu::ExprId{emitExpr(i->object)};
      for (Expr* idx : i->indices) r.indices.push_back(cu::ExprId{emitExpr(idx)});
      rec.payload = r;
      break;
    }
    case ExprKind::StringSlice: {
      StringSlice* s = static_cast<StringSlice*>(e);
      cu::StringSliceExpr r;
      r.string = cu::ExprId{emitExpr(s->object)};
      r.begin = cu::ExprId{emitExpr(s->begin)};
      r.end = cu::ExprId{emitExpr(s->end)};
      rec.payload = r;
      break;
    }
    case ExprKind::Block: {
      Block* b = static_cast<Block*>(e);
      cu::BlockExpr r;
      r.scope = cu::ScopeId{scopeId(b->scope)};
      for (Stmt* s : b->statements) r.statements.push_back(cu::StmtId{emitStmt(s)});
      if (b->tail) r.tail = cu::ExprId{emitExpr(b->tail)};
      rec.payload = r;
      break;
    }
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      cu::IfExpr r;
      r.condition = cu::ExprId{emitExpr(i->condition)};
      r.then_block = cu::ExprId{emitExpr(i->thenBlock)};
      if (i->elseBranch) r.else_branch = cu::ExprId{emitExpr(i->elseBranch)};
      rec.payload = r;
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      cu::MatchExpr r;
      r.subject = cu::ExprId{emitExpr(m->subject)};
      for (MatchArm& arm : m->arms) {
        cu::MatchArm out;
        out.span = mapSpan(arm.span);
        if (arm.isPredicate) {
          out.pattern = cu::PredicatePattern{cu::ExprId{emitExpr(arm.pattern)}};
        } else {
          out.pattern = cu::ValuePattern{cu::ExprId{emitExpr(arm.pattern)}};
        }
        out.body = cu::ExprId{emitExpr(arm.body)};
        r.arms.push_back(std::move(out));
      }
      if (m->elseBlock) r.else_block = cu::ExprId{emitExpr(m->elseBlock)};
      rec.payload = r;
      break;
    }
    case ExprKind::Await: {
      cu::AwaitExpr r;
      r.task = cu::ExprId{emitExpr(static_cast<Await*>(e)->task)};
      rec.payload = r;
      break;
    }
    case ExprKind::Name:
    case ExprKind::CallSite:
      // These parser-only nodes must not reach the middle-end contract.
      emissionFailed_ = true;
      rec.payload = cu::NoneLiteral{};
      break;
  }

  std::uint32_t id = static_cast<std::uint32_t>(out_->expressions.size()) + 1;
  out_->expressions.push_back(std::move(rec));
  exprIds_[e] = id;
  return id;
}

// --- statements --------------------------------------------------------------

std::uint32_t ContractEmitter::emitStmt(Stmt* s) {
  if (!s) return 0;
  auto it = stmtIds_.find(s);
  if (it != stmtIds_.end()) return it->second;

  cu::Stmt rec;
  rec.node = header(s->span, s->synthesized);
  const std::uint32_t id = static_cast<std::uint32_t>(out_->statements.size()) + 1;
  // Reserve the statement ID before walking children. Break/continue targets
  // may point back to the loop currently being emitted.
  out_->statements.emplace_back();
  stmtIds_[s] = id;

  switch (s->kind) {
    case StmtKind::ExprStmt: {
      cu::ExprStmt r;
      r.expression = cu::ExprId{emitExpr(static_cast<ExprStmt*>(s)->expr)};
      rec.payload = r;
      break;
    }
    case StmtKind::DeclStmt: {
      cu::DeclStmt r;
      r.declaration = cu::DeclId{declId(static_cast<DeclStmt*>(s)->decl)};
      rec.payload = r;
      break;
    }
    case StmtKind::While: {
      WhileStmt* w = static_cast<WhileStmt*>(s);
      cu::WhileStmt r;
      r.condition = cu::ExprId{emitExpr(w->condition)};
      r.body = cu::ExprId{emitExpr(w->body)};
      rec.payload = r;
      break;
    }
    case StmtKind::ForRange: {
      ForRangeStmt* f = static_cast<ForRangeStmt*>(s);
      cu::ForRangeStmt r;
      r.variable = cu::DeclId{declId(f->variable->decl)};
      r.iteration_scope = cu::ScopeId{scopeId(f->iterationScope)};
      r.start = cu::ExprId{emitExpr(f->start)};
      r.stop = cu::ExprId{emitExpr(f->stop)};
      r.step = cu::ExprId{emitExpr(f->step)};
      r.body = cu::ExprId{emitExpr(f->body)};
      rec.payload = r;
      break;
    }
    case StmtKind::ForEach: {
      ForEachStmt* f = static_cast<ForEachStmt*>(s);
      cu::ForEachStmt r;
      r.variable = cu::DeclId{declId(f->variable->decl)};
      r.iteration_scope = cu::ScopeId{scopeId(f->iterationScope)};
      r.kind = mapIterable(f->iterKind);
      r.iterable = cu::ExprId{emitExpr(f->iterable)};
      r.body = cu::ExprId{emitExpr(f->body)};
      rec.payload = r;
      break;
    }
    case StmtKind::Return: {
      ReturnStmt* ret = static_cast<ReturnStmt*>(s);
      cu::ReturnStmt r;
      r.function = cu::DeclId{declId(ret->function->decl)};
      if (ret->value) r.value = cu::ExprId{emitExpr(ret->value)};
      rec.payload = r;
      break;
    }
    case StmtKind::Break: {
      cu::BreakStmt r;
      r.loop = cu::StmtId{emitStmt(static_cast<BreakStmt*>(s)->loop)};
      rec.payload = r;
      break;
    }
    case StmtKind::Continue: {
      cu::ContinueStmt r;
      r.loop = cu::StmtId{emitStmt(static_cast<ContinueStmt*>(s)->loop)};
      rec.payload = r;
      break;
    }
    case StmtKind::Yield: {
      YieldStmt* y = static_cast<YieldStmt*>(s);
      cu::YieldStmt r;
      r.function = cu::DeclId{declId(y->function->decl)};
      r.value = cu::ExprId{emitExpr(y->value)};
      rec.payload = r;
      break;
    }
  }

  out_->statements[id - 1] = std::move(rec);
  return id;
}

// --- main entry --------------------------------------------------------------

bool ContractEmitter::emit(cu::TranslationUnit& out) {
  if (sema_.hasErrors()) return false;
  emissionFailed_ = false;
  out_ = &out;

  out.contract_version = cu::ContractVersion{1, 0};
  out.semantic_baseline = opts_.semanticBaseline;
  out.checks = cu::SemanticChecks{true, true, true, true, true, true};

  // Files mirror the SourceManager registration order (FileId = index + 1).
  out.files.reserve(sm_.fileCount());
  for (std::uint32_t i = 0; i < sm_.fileCount(); ++i) {
    cu::SourceFile f;
    f.display_path = sm_.displayPath(i);
    f.utf8_content = sm_.content(i);
    out.files.push_back(std::move(f));
  }

  // Phase A: reserve declaration IDs in deterministic order.
  collectDeclarations();

  // Phase B: emit scopes/expressions/statements/borrows from all bodies.
  auto emitFunctionBody = [&](FuncDecl* fn) {
    if (!fn || !fn->body) return;
    scopeId(fn->functionScope);
    emitExpr(fn->body);
  };
  for (ModuleInfo* module : sema_.allModules()) {
    scopeId(module->scope);
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Var && d->var->initializer) {
        emitExpr(d->var->initializer);
      }
      if (d->kind == Decl::Kind::Func) emitFunctionBody(d->func);
      if (d->kind == Decl::Kind::Class) {
        ClassDecl* klass = d->klass;
        for (Decl* m : klass->members) {
          if (m->kind == Decl::Kind::Var && m->var->initializer) {
            emitExpr(m->var->initializer);
          }
          if (m->kind == Decl::Kind::Func) emitFunctionBody(m->func);
        }
        if (klass->synthesizedCtor) emitFunctionBody(klass->synthesizedCtor);
      }
    }
  }

  // Phase C: fill the declaration table, mirroring collectDecl's order.
  fillDeclarations();

  // Function semantic summaries.
  for (ModuleInfo* module : sema_.allModules()) {
    for (Decl* d : module->decls) {
      emitSummary(d->func);
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) emitSummary(m->func);
        if (d->klass->synthesizedCtor) emitSummary(d->klass->synthesizedCtor);
      }
    }
  }

  // Modules.
  std::unordered_map<ModuleInfo*, std::uint32_t> moduleIds;
  std::vector<std::pair<ModuleInfo*, std::vector<ModuleInfo*>>> importPatch;
  out.modules.reserve(sema_.allModules().size());
  out.primary_modules.reserve(sema_.primaryModules().size());
  importPatch.reserve(sema_.allModules().size());
  for (ModuleInfo* m : sema_.allModules()) {
    std::uint32_t id = static_cast<std::uint32_t>(out.modules.size()) + 1;
    moduleIds[m] = id;
    cu::Module rec;
    rec.package_name = m->packageName;
    rec.module_name = m->moduleName;
    rec.scope = cu::ScopeId{scopeId(m->scope)};
    for (std::size_t i = 0; i < m->imports.size(); ++i) {
      cu::Import imp;
      imp.span = mapSpan(m->importSpans[i]);
      imp.module = cu::ModuleId{0}; // patched below
      rec.imports.push_back(imp);
    }
    for (Decl* d : m->decls) {
      rec.declarations.push_back(cu::DeclId{declId(d)});
    }
    importPatch.emplace_back(m, m->imports);
    out.modules.push_back(std::move(rec));
  }
  for (std::size_t i = 0; i < importPatch.size(); ++i) {
    for (std::size_t j = 0; j < importPatch[i].second.size(); ++j) {
      out.modules[i].imports[j].module = cu::ModuleId{moduleIds[importPatch[i].second[j]]};
    }
  }
  // Declaration ownership is independent of the primary input order. The
  // placeholder written while walking declarations must be replaced for every
  // function, member, parameter and imported builtin before lowering sees it.
  for (const auto& entry : declIds_) {
    const Decl* declaration = entry.first;
    ModuleInfo* sourceModule = declaration->module;
    for (const Scope* scope = declaration->scope; !sourceModule && scope; scope = scope->parent)
      sourceModule = scope->module;
    if (!sourceModule && declaration->ownerClass && declaration->ownerClass->decl)
      sourceModule = declaration->ownerClass->decl->module;
    auto owner = moduleIds.find(sourceModule);
    if (owner == moduleIds.end()) {
      emissionFailed_ = true;
      continue;
    }
    out.declarations[entry.second - 1].module = cu::ModuleId{owner->second};
  }
  // Scope.module ownership: the package scope uses the first primary module as
  // its representative module (契约 §3.2).
  std::uint32_t representativeId = 1;
  if (!sema_.primaryModules().empty()) {
    representativeId = moduleIds[sema_.primaryModules().front()];
  }
  for (const auto& entry : scopeIds_) {
    const Scope* s = static_cast<const Scope*>(entry.first);
    std::uint32_t moduleId = representativeId;
    if (s->module) {
      auto it = moduleIds.find(s->module);
      if (it != moduleIds.end()) moduleId = it->second;
    }
    out.scopes[entry.second - 1].module = cu::ModuleId{moduleId};
  }
  for (ModuleInfo* m : sema_.primaryModules()) {
    out.primary_modules.push_back(cu::ModuleId{moduleIds[m]});
  }

  // Pending decisions based on actual usage in this unit.
  scanForPendingDecisions();
  registerPendingDecisions();

  out_ = nullptr;
  return !emissionFailed_;
}

// ---------------------------------------------------------------------------
// Pending-decision scanning (契约 §18.3: only issues affecting this unit).
// ---------------------------------------------------------------------------

void ContractEmitter::scanForPendingDecisions() {
  auto scanVar = [&](VarDecl* var) {
    if (var && var->type && var->type->isArrayParam() && !usedArrayParamShape_) {
      usedArrayParamShape_ = true;
      firstArrayParamSpan_ = var->decl->span;
      firstArrayParamDecl_ = var->decl;
    }
  };
  auto scanFn = [&](FuncDecl* fn) {
    if (!fn || !fn->body) return;
    for (VarDecl* p : fn->params) scanVar(p);
    scanFnIssues(fn);
  };
  for (ModuleInfo* module : sema_.allModules()) {
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Var) scanVar(d->var);
      if (d->kind == Decl::Kind::Func) scanFn(d->func);
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Var) scanVar(m->var);
          if (m->kind == Decl::Kind::Func) scanFn(m->func);
        }
        if (d->klass->synthesizedCtor) scanFn(d->klass->synthesizedCtor);
      }
    }
  }
}

void ContractEmitter::scanFnIssues(FuncDecl* fn) {
  if (!fn || !fn->body) return;
  bool inAsync = fn->isAsync();
  for (Stmt* s : fn->body->statements) scanStmtIssues(s, inAsync);
  scanExprIssues(fn->body->tail, inAsync);
}

void ContractEmitter::scanStmtIssues(Stmt* s, bool inAsync) {
  if (!s) return;
  switch (s->kind) {
    case StmtKind::ExprStmt: scanExprIssues(static_cast<ExprStmt*>(s)->expr, inAsync); break;
    case StmtKind::DeclStmt: {
      Decl* d = static_cast<DeclStmt*>(s)->decl;
      if (d->kind == Decl::Kind::Var && d->var->initializer) {
        scanExprIssues(d->var->initializer, inAsync);
      }
      break;
    }
    case StmtKind::While: {
      WhileStmt* w = static_cast<WhileStmt*>(s);
      scanExprIssues(w->condition, inAsync);
      for (Stmt* b : w->body->statements) scanStmtIssues(b, inAsync);
      scanExprIssues(w->body->tail, inAsync);
      break;
    }
    case StmtKind::ForRange: {
      ForRangeStmt* f = static_cast<ForRangeStmt*>(s);
      scanExprIssues(f->start, inAsync);
      scanExprIssues(f->stop, inAsync);
      scanExprIssues(f->step, inAsync);
      for (Stmt* b : f->body->statements) scanStmtIssues(b, inAsync);
      scanExprIssues(f->body->tail, inAsync);
      break;
    }
    case StmtKind::ForEach: {
      ForEachStmt* f = static_cast<ForEachStmt*>(s);
      scanExprIssues(f->iterable, inAsync);
      for (Stmt* b : f->body->statements) scanStmtIssues(b, inAsync);
      scanExprIssues(f->body->tail, inAsync);
      break;
    }
    case StmtKind::Return: {
      ReturnStmt* r = static_cast<ReturnStmt*>(s);
      if (r->value && r->value->kind == ExprKind::BindRef &&
          r->value->info.borrow &&
          r->value->info.borrow->origin == BorrowOrigin::View) {
        markViewAcrossCall(r->span);
      }
      scanExprIssues(r->value, inAsync);
      break;
    }
    case StmtKind::Yield: scanExprIssues(static_cast<YieldStmt*>(s)->value, inAsync); break;
    default:
      break;
  }
}

void ContractEmitter::scanExprIssues(Expr* e, bool inAsync) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::Call: {
      Call* c = static_cast<Call*>(e);
      if (c->receiver) scanExprIssues(c->receiver, inAsync);
      for (const CallArg& ca : c->args) {
        scanExprIssues(ca.expression, inAsync);
        if (ca.expression && ca.expression->info.borrow &&
            ca.expression->info.borrow->origin == BorrowOrigin::View) {
          markViewAcrossCall(ca.expression->span);
        }
        if (inAsync && ca.binding == BindingMode::CallReadOnlyAlias) {
          markAsyncTempBorrow(ca.expression->span);
        }
      }
      break;
    }
    case ExprKind::Construct: {
      Construct* c = static_cast<Construct*>(e);
      for (const CallArg& ca : c->args) scanExprIssues(ca.expression, inAsync);
      break;
    }
    case ExprKind::Read:
      scanExprIssues(static_cast<Read*>(e)->place, inAsync);
      break;
    case ExprKind::Unary:
      scanExprIssues(static_cast<Unary*>(e)->operand, inAsync);
      break;
    case ExprKind::Binary: {
      Binary* b = static_cast<Binary*>(e);
      scanExprIssues(b->lhs, inAsync);
      scanExprIssues(b->rhs, inAsync);
      break;
    }
    case ExprKind::Convert:
      scanExprIssues(static_cast<Convert*>(e)->operand, inAsync);
      break;
    case ExprKind::MaterializeTemp:
      scanExprIssues(static_cast<MaterializeTemp*>(e)->value, inAsync);
      break;
    case ExprKind::BindRef: {
      BindRef* b = static_cast<BindRef*>(e);
      scanExprIssues(b->place, inAsync);
      if (b->info.borrow && b->info.borrow->origin == BorrowOrigin::View) {
        markViewAcrossCall(b->span);
      }
      break;
    }
    case ExprKind::Assign: {
      Assign* a = static_cast<Assign*>(e);
      scanExprIssues(a->target, inAsync);
      scanExprIssues(a->value, inAsync);
      break;
    }
    case ExprKind::MultiAssign: {
      MultiAssign* m = static_cast<MultiAssign*>(e);
      for (Expr* t : m->targets) scanExprIssues(t, inAsync);
      for (Expr* v : m->values) scanExprIssues(v, inAsync);
      break;
    }
    case ExprKind::ArrayLit:
      for (Expr* el : static_cast<ArrayLit*>(e)->elements) scanExprIssues(el, inAsync);
      break;
    case ExprKind::Field:
      scanExprIssues(static_cast<Field*>(e)->object, inAsync);
      break;
    case ExprKind::Index: {
      Index* i = static_cast<Index*>(e);
      scanExprIssues(i->object, inAsync);
      for (Expr* idx : i->indices) scanExprIssues(idx, inAsync);
      break;
    }
    case ExprKind::StringSlice: {
      StringSlice* s = static_cast<StringSlice*>(e);
      scanExprIssues(s->object, inAsync);
      scanExprIssues(s->begin, inAsync);
      scanExprIssues(s->end, inAsync);
      break;
    }
    case ExprKind::Block: {
      Block* b = static_cast<Block*>(e);
      for (Stmt* s : b->statements) scanStmtIssues(s, inAsync);
      scanExprIssues(b->tail, inAsync);
      break;
    }
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      scanExprIssues(i->condition, inAsync);
      scanExprIssues(i->thenBlock, inAsync);
      scanExprIssues(i->elseBranch, inAsync);
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      scanExprIssues(m->subject, inAsync);
      for (MatchArm& arm : m->arms) {
        scanExprIssues(arm.pattern, inAsync);
        scanExprIssues(arm.body, inAsync);
      }
      scanExprIssues(m->elseBlock, inAsync);
      break;
    }
    case ExprKind::Await:
      scanExprIssues(static_cast<Await*>(e)->task, inAsync);
      break;
    default:
      break;
    }
}

void ContractEmitter::registerPendingDecisions() {
  if (usedArrayParamShape_) {
    cu::PendingDecision pd;
    pd.issue = cu::OpenIssue::ArrayShapeProtocol;
    pd.kind = cu::PendingDecisionKind::InterfaceDesign;
    pd.node = cu::NodeId{declId(firstArrayParamDecl_)};
    pd.spec_reference = "contract 4.4/9.1 (S-35)";
    pd.detail =
        "unit uses erased-shape array parameters (array[T]/array); the runtime shape "
        "transmission protocol between middle-end and runtime is not yet specified";
    out_->pending_decisions.push_back(std::move(pd));
  }
  if (usedViewAcrossCall_) {
    cu::PendingDecision pd;
    pd.issue = cu::OpenIssue::StringViewABI;
    pd.kind = cu::PendingDecisionKind::InterfaceDesign;
    pd.node = cu::NodeId{nextNodeId_++}; // dedicated tracking node id
    pd.spec_reference = "contract 10.3/18.3 P02 (S-38)";
    pd.detail =
        "a string view crosses a call boundary; the view descriptor and cross-call "
        "owner-keeping ABI are not yet designed";
    out_->pending_decisions.push_back(std::move(pd));
  }
  if (usedAsyncCallBorrowTemp_) {
    cu::PendingDecision pd;
    pd.issue = cu::OpenIssue::AsyncBorrowLifetime;
    pd.kind = cu::PendingDecisionKind::InterfaceDesign;
    pd.node = cu::NodeId{nextNodeId_++};
    pd.spec_reference = "contract 14.5/18.3 P05";
    pd.detail =
        "an async function binds a call-period read-only temporary; the task-frame "
        "protocol for keeping such sources alive across suspension points is not yet "
        "designed";
    out_->pending_decisions.push_back(std::move(pd));
  }
}

} // namespace nova
