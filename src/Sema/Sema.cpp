#include "nova/Sema/Sema.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace nova {

static bool containsYieldExpr(Expr* e);

Sema::Sema(AstContext& ctx, const SourceManager& sm, DiagnosticEngine& diags,
           std::string packageName, FileIndex uniFile, FileIndex mathFile)
    : ctx(ctx),
      diags(diags),
      packageName_(std::move(packageName)),
      sm_(sm),
      uniFile_(uniFile),
      mathFile_(mathFile),
      bty_(pool_) {}

void Sema::note(Severity sev, const char* code, std::string msg, SourceRange r) {
  diags.report(sev, code, std::move(msg), r);
}

void Sema::error(const char* code, std::string msg, SourceRange r,
                 std::vector<Diagnostic> notes) {
  diags.report(Severity::Error, code, std::move(msg), r, std::move(notes));
}

// ---------------------------------------------------------------------------
// Pass 1: setup.
// ---------------------------------------------------------------------------

void Sema::run(std::vector<ModuleInfo*>& modules, std::vector<ParseOutput*> parseOutputs) {
  parseOutputs_ = std::move(parseOutputs);
  setupModules(modules);
  createBuiltinModules();
  processImports();
  processDeclarations();
  processClasses();
  processConstants();
  processBodies();
  runFlowChecks();
}

void Sema::setupModules(std::vector<ModuleInfo*>& modules) {
  packageScope_ = makeScope(ScopeKind::Package, nullptr, nullptr);
  for (ModuleInfo* m : modules) {
    m->scope = makeScope(ScopeKind::Module, packageScope_, m);
    userModules_.push_back(m);
  }
  allModules_ = userModules_;
  primaryModules_ = userModules_;
}

Scope* Sema::makeScope(ScopeKind kind, Scope* parent, ModuleInfo* module) {
  Scope* s = ctx.make<Scope>();
  s->kind = kind;
  s->parent = parent;
  s->module = module;
  return s;
}

// ---------------------------------------------------------------------------
// Built-in interface modules: uni (语言级入口) and math.
//
// These are synthesized ModuleInfos with ImportedNova declarations. Their
// physical symbols are resolved by the middle-end/ABI layer; the frontend only
// fixes the semantic signatures (契约 §9.8: 普通库函数用 FunctionDecl 交接).
// ---------------------------------------------------------------------------

static FuncDecl* makeBuiltinFunc(AstContext& ctx, ModuleInfo* module, FileIndex file,
                                 const std::string& name, BuiltinOp op, bool variadic,
                                 SourceRange span) {
  (void)file;
  Decl* d = ctx.make<Decl>();
  d->kind = Decl::Kind::Func;
  d->name = name;
  d->span = span;
  d->module = module;
  d->visibility = Visibility::Public;
  FuncDecl* fn = ctx.make<FuncDecl>();
  fn->decl = d;
  d->func = fn;
  fn->builtin = op;
  fn->linkage = Linkage::ImportedNova;
  fn->hasTypedVariadicTail = variadic;
  fn->resultTypeExplicit = true;
  module->decls.push_back(d);
  if (module->scope) module->scope->add(d);
  return fn;
}

static VarDecl* makeBuiltinParam(AstContext& ctx, FuncDecl* fn, ModuleInfo* module,
                                 const std::string& name, const Type* type,
                                 BindingMode binding, bool objectReadonly) {
  Decl* d = ctx.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->name = name;
  d->module = module;
  d->visibility = Visibility::Public;
  VarDecl* var = ctx.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->type = type;
  var->storage = Storage::Parameter;
  var->binding = binding;
  var->objectReadonly = objectReadonly;
  var->bindingReadonly = true;
  fn->params.push_back(var);
  return var;
}

void Sema::createBuiltinModules() {
  // --- uni ---
  uniModule_ = ctx.make<ModuleInfo>();
  uniModule_->packageName = "uni";
  uniModule_->moduleName = "uni";
  uniModule_->synthesized = true;
  uniModule_->file = uniFile_;
  uniModule_->scope = makeScope(ScopeKind::Module, packageScope_, uniModule_);
  allModules_.push_back(uniModule_);

  SourceRange span{uniFile_, 0, 0};

  uniPrint_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "print", BuiltinOp::Print, true, span);
  uniPrintln_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "println", BuiltinOp::Println, true, span);
  uniPrint_->result = {bty_.Void, ResultMode::Value};
  uniPrintln_->result = {bty_.Void, ResultMode::Value};
  // print/println(fmt: &string const, tail...)
  makeBuiltinParam(ctx, uniPrint_, uniModule_, "fmt", bty_.String,
                   BindingMode::CallReadOnlyAlias, true);
  makeBuiltinParam(ctx, uniPrintln_, uniModule_, "fmt", bty_.String,
                   BindingMode::CallReadOnlyAlias, true);
  uniPrint_->paramEffects.push_back(ParameterEffectKind::Read);
  uniPrintln_->paramEffects.push_back(ParameterEffectKind::Read);
  uniPrint_->receiverEffect = ParameterEffectKind::None;
  uniPrintln_->receiverEffect = ParameterEffectKind::None;

  uniInput_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "input", BuiltinOp::Input, true, span);
  uniInput_->result = {bty_.Void, ResultMode::Value};
  uniInput_->paramEffects.push_back(ParameterEffectKind::InitializeOnNormalReturn);

  uniExit_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "exit", BuiltinOp::ProcessExit, false, span);
  uniExit_->result = {bty_.Void, ResultMode::Value};
  makeBuiltinParam(ctx, uniExit_, uniModule_, "code", bty_.Int, BindingMode::Value, false);
  uniExit_->paramEffects.push_back(ParameterEffectKind::Read);

  // bool-success-write input variants (第五章 §3.6, adopted by 契约 §9.8/§17.11).
  uniInputInt_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "input_int", BuiltinOp::None, false, span);
  uniInputInt_->result = {bty_.Bool, ResultMode::Value};
  makeBuiltinParam(ctx, uniInputInt_, uniModule_, "target", bty_.Int, BindingMode::MutableAlias, false);
  uniInputInt_->paramEffects.push_back(ParameterEffectKind::InitializeOnTrueReturn);

  uniInputFloat_ = makeBuiltinFunc(ctx, uniModule_, uniFile_, "input_float", BuiltinOp::None, false, span);
  uniInputFloat_->result = {bty_.Bool, ResultMode::Value};
  makeBuiltinParam(ctx, uniInputFloat_, uniModule_, "target", bty_.Float, BindingMode::MutableAlias, false);
  uniInputFloat_->paramEffects.push_back(ParameterEffectKind::InitializeOnTrueReturn);

  // --- math ---
  mathModule_ = ctx.make<ModuleInfo>();
  mathModule_->packageName = "math";
  mathModule_->moduleName = "math";
  mathModule_->synthesized = true;
  mathModule_->file = mathFile_;
  mathModule_->scope = makeScope(ScopeKind::Module, packageScope_, mathModule_);
  allModules_.push_back(mathModule_);

  SourceRange mspan{mathFile_, 0, 0};
  auto makeMath = [&](const std::string& name, const Type* result,
                      std::initializer_list<const Type*> params) {
    FuncDecl* fn = makeBuiltinFunc(ctx, mathModule_, mathFile_, name, BuiltinOp::None, false, mspan);
    fn->result = {result, ResultMode::Value};
    int idx = 0;
    for (const Type* p : params) {
      makeBuiltinParam(ctx, fn, mathModule_, "a" + std::to_string(idx++), p,
                       BindingMode::Value, false);
      fn->paramEffects.push_back(ParameterEffectKind::Read);
    }
    return fn;
  };
  auto makeConstant=[&](const std::string& name,double value) {
    auto* declaration=ctx.make<Decl>();declaration->kind=Decl::Kind::Var;
    declaration->name=name;declaration->span=mspan;declaration->module=mathModule_;
    declaration->visibility=Visibility::Public;declaration->synthesized=true;
    auto* variable=ctx.make<VarDecl>();declaration->var=variable;variable->decl=declaration;
    variable->type=bty_.Float;variable->storage=Storage::GlobalConstant;
    variable->bindingReadonly=true;variable->objectReadonly=true;
    auto* literal=ctx.make<FloatLit>();literal->kind=ExprKind::FloatLit;
    literal->span=mspan;literal->synthesized=true;literal->value=value;
    static_assert(sizeof(literal->bits)==sizeof(value));std::memcpy(&literal->bits,&value,sizeof(value));
    literal->info.type=bty_.Float;literal->info.category=Category::Value;
    variable->initializer=literal;
    mathModule_->decls.push_back(declaration);mathModule_->scope->add(declaration);
  };
#define NOVA_MATH_INT1(name, bridge, symbol, implementation) makeMath(#name,bty_.Int,{bty_.Int});
#define NOVA_MATH_FLOAT1(name, bridge, symbol, implementation) makeMath(#name,bty_.Float,{bty_.Float});
#define NOVA_MATH_FLOAT2(name, bridge, symbol, implementation) makeMath(#name,bty_.Float,{bty_.Float,bty_.Float});
#define NOVA_MATH_CONSTANT(name, bridge, symbol, value) makeConstant(#name,value);
#include "nova/Std/Math.def"
#undef NOVA_MATH_INT1
#undef NOVA_MATH_FLOAT1
#undef NOVA_MATH_FLOAT2
#undef NOVA_MATH_CONSTANT
}

// ---------------------------------------------------------------------------
// Pass 2: imports.
// ---------------------------------------------------------------------------

ModuleInfo* Sema::findModule(const std::string& packageName, const std::string& moduleName) const {
  for (ModuleInfo* m : allModules_) {
    if (m->packageName == packageName && m->moduleName == moduleName) return m;
  }
  return nullptr;
}

void Sema::processImports() {
  for (std::size_t i = 0; i < userModules_.size(); ++i) {
    ModuleInfo* module = userModules_[i];
    ParseOutput* po = parseOutputs_[i];
    for (auto& [parts, span] : po->importDecls) {
      const std::string& head = parts[0];
      if (head == "uni") {
        if (parts.size() != 1) {
          error(diag::ImportResolve, "invalid import: 'uni' is a single preimported package",
                span);
        }
        continue; // import uni; is a no-op (§11.5 [1])
      }
      if (head == "math") {
        if (parts.size() != 1) {
          error(diag::ImportResolve, "invalid import: expected 'import math;'", span);
          continue;
        }
        module->imports.push_back(mathModule_);
        module->importSpans.push_back(span);
        continue;
      }
      if (head == packageName_) {
        // import ownPackage::module; introduces bare names (§11.3 [1]).
        if (parts.size() != 2) {
          error(diag::ImportResolve, "expected 'import " + packageName_ + "::module;'", span);
          continue;
        }
        ModuleInfo* target = findModule(packageName_, parts[1]);
        if (!target) {
          error(diag::ImportResolve, "cannot resolve module '" + parts[1] +
                                          "' in package '" + packageName_ + "'",
                span);
          continue;
        }
        module->imports.push_back(target);
        module->importSpans.push_back(span);
        continue;
      }
      error(diag::ImportResolve,
            "cannot resolve package '" + head +
                "': external packages require nvp dependency metadata, which this "
                "frontend build does not load",
            span);
    }
  }
  for (ModuleInfo* module : userModules_) {
    checkModuleNameClashes(module);
  }
}

void Sema::checkModuleNameClashes(ModuleInfo* module) {
  std::set<std::string> importedNames;
  for (ModuleInfo* imported : module->imports) {
    const std::string& n = imported->moduleName;
    if (!importedNames.insert(n).second) {
      continue; // duplicate import is idempotent (§11.3 [4]); reported once below
    }
    // Conflict with a top-level name or another import → error (§11.3 [3]).
    std::vector<Decl*> local = module->scope->find(n);
    if (!local.empty()) {
      error(diag::Redefinition,
            "imported module name '" + n + "' conflicts with a top-level declaration (§11.3 [3])",
            imported == mathModule_ && module->importSpans.empty() ? SourceRange{} : SourceRange{},
            {});
    }
  }
  // Duplicate idempotent imports are allowed; only distinct names matter.
}

// ---------------------------------------------------------------------------
// Pass 3: declarations.
// ---------------------------------------------------------------------------

const Type* Sema::resolveTypeExpr(const ParsedType& pt, bool paramContext) {
  switch (pt.kind) {
    case ParsedType::BuiltinT: {
      switch (pt.builtin) {
        case BuiltinKind::Void: return bty_.Void;
        case BuiltinKind::Bool: return bty_.Bool;
        case BuiltinKind::Char: return bty_.Char;
        case BuiltinKind::Int: return bty_.Int;
        case BuiltinKind::Float: return bty_.Float;
        case BuiltinKind::String: return bty_.String;
      }
      return bty_.Void;
    }
    case ParsedType::NamedT: {
      ResolvedName r = resolveNameExpr(pt.nameParts, pt.span);
      if (r.kind == ResolvedName::ClassT) {
        return pool_.classType(r.klass);
      }
      if (r.kind == ResolvedName::AliasT) {
        return r.alias->canonicalType;
      }
      error(diag::NotAType, "'" + pt.nameParts[0] + "' does not name a type", pt.span);
      return bty_.Void;
    }
    case ParsedType::ArrayT: {
      const Type* elem = resolveTypeExpr(*pt.elem, false);
      if (elem->isVoid()) {
        error(diag::ArrayElemType, "void is not a valid array element type (§3.2)", pt.elem->span);
        return bty_.Void;
      }
      if (elem->isArrayParam() || elem->isFixedArray()) {
        error(diag::ArrayElemType, "array element types must not themselves be arrays (S-41)",
              pt.elem->span);
        return bty_.Void;
      }
      if (elem->isTask() || elem->isStream()) {
        error(diag::ArrayElemType, "task/stream handles cannot be stored in arrays (§12.2 [3])",
              pt.elem->span);
        return bty_.Void;
      }
      std::vector<std::uint64_t> dims;
      for (Expr* dim : pt.dims) {
        bool valueContext = true;
        Expr* checked = checkExpr(dim, valueContext);
        ConstValue v;
        if (!constEval(checked, &v) || !v.isInt) {
          error(diag::NotConstant, "array dimensions must be compile-time positive integers (§9.1 [1])",
                checked->span);
          dims.push_back(1);
          continue;
        }
        if (v.i <= 0) {
          error(diag::ArrayShape, "array dimensions must be positive integers (§9.1 [1])",
                checked->span);
          dims.push_back(1);
          continue;
        }
        dims.push_back(static_cast<std::uint64_t>(v.i));
      }
      if (dims.empty()) {
        error(diag::ArrayShape, "array type requires at least one dimension", pt.span);
        dims.push_back(1);
      }
      return pool_.fixedArray(elem, std::move(dims));
    }
    case ParsedType::ArrayParamT: {
      if (!pt.elem) return pool_.arrayParam(nullptr);
      const Type* elem = resolveTypeExpr(*pt.elem, false);
      if (elem->isVoid() || elem->isFixedArray() || elem->isArrayParam() ||
          elem->isTask() || elem->isStream()) {
        error(diag::ArrayElemType, "invalid erased-shape array element type (§4.4)", pt.elem->span);
        return pool_.arrayParam(nullptr);
      }
      return pool_.arrayParam(elem);
    }
    case ParsedType::RefT: {
      const Type* obj = resolveTypeExpr(*pt.elem, paramContext);
      if (obj->isVoid()) {
        error(diag::TypeMismatch, "references to void are not valid", pt.elem->span);
      }
      return obj;
    }
  }
  return bty_.Void;
}

bool Sema::resolveParsedType(const ParsedType& pt, const Type** out, BindingMode* binding,
                             bool* objectReadonly, bool paramContext, SourceRange span) {
  const Type* obj = resolveTypeExpr(pt, paramContext);
  if (obj->isVoid()) return false;
  BindingMode mode = BindingMode::Value;
  bool objReadonly = false;
  if (pt.kind == ParsedType::RefT) {
    if (pt.constPrefix) {
      mode = BindingMode::ReadOnlyAlias;
      objReadonly = true;
    } else if (pt.constSuffix) {
      if (!paramContext) {
        error(diag::TypeMismatch,
              "'&T const' (call-period read-only view) is only valid as a parameter "
              "type (§7.1)",
              span);
      }
      mode = BindingMode::CallReadOnlyAlias;
      objReadonly = true;
    } else {
      mode = BindingMode::MutableAlias;
    }
  } else if (pt.constPrefix) {
    // Bare "const T": read-only binding; class types equivalent to const &T.
    objReadonly = true;
    if (obj->isClass() || obj->isString() || obj->isFixedArray()) {
      mode = BindingMode::ReadOnlyAlias;
    } else {
      mode = BindingMode::Value;
    }
  }
  *out = obj;
  *binding = mode;
  *objectReadonly = objReadonly;
  return true;
}

void Sema::declareTopLevel(ModuleInfo* module) {
  // Register all top-level declarations first (two-pass: forward references
  // among top-level items are allowed, §2.1 [4]).
  for (Decl* d : module->decls) {
    d->module = module;
    d->scope = module->scope;
    std::vector<Decl*> existing = module->scope->find(d->name);
    bool nameIsFunction = d->kind == Decl::Kind::Func;
    for (Decl* e : existing) {
      bool eIsFunction = e->kind == Decl::Kind::Func;
      if (nameIsFunction && eIsFunction) continue; // overloads share the name
      if (nameIsFunction != eIsFunction) continue; // values and functions have separate lookup namespaces
      error(diag::Redefinition,
            "duplicate top-level declaration '" + d->name + "' (classes, type aliases "
            "and constants must be unique, and class names must not collide with "
            "function names, §2.1 [2])",
            d->span, {Diagnostic{Severity::Note, "", "previous declaration is here", e->span, {}}});
      break;
    }
    module->scope->add(d);
  }
}

void Sema::resolveFunctionSignature(FuncDecl* fn, ModuleInfo* module) {
  (void)module;
  if (fn->functionScope == nullptr) {
    fn->functionScope = makeScope(ScopeKind::Function,
                                  fn->decl->ownerClass
                                      ? (fn->decl->ownerClass->decl->module
                                             ? fn->decl->ownerClass->decl->module->scope
                                             : packageScope_)
                                      : (fn->decl->module ? fn->decl->module->scope : packageScope_),
                                  fn->decl->module);
  }

  // Parameters.
  std::set<std::string> paramNames;
  for (VarDecl* p : fn->params) {
    p->decl->scope = fn->functionScope;
    p->decl->module = fn->decl->module;
    p->decl->ownerClass = fn->decl->ownerClass;
    // Find the pending type for this parameter.
    const ParsedType* pt = nullptr;
    for (ParseOutput* po : parseOutputs_) {
      auto found = po->pendingVarTypes.find(p);
      if (found != po->pendingVarTypes.end()) {
        pt = found->second.get();
        break;
      }
    }
    if (!pt) {
      error(diag::Syntax, "internal: parameter without parsed type", p->decl->span);
      continue;
    }
    const Type* type = nullptr;
    BindingMode binding = BindingMode::Value;
    bool objReadonly = false;
    if (resolveParsedType(*pt, &type, &binding, &objReadonly, /*paramContext=*/true, p->decl->span)) {
      p->type = type;
      p->binding = binding;
      p->objectReadonly = objReadonly;
      p->bindingReadonly = true; // parameters cannot be rebound
      if (binding == BindingMode::Value && pt->kind != ParsedType::RefT && !pt->constPrefix) {
        p->bindingReadonly = false; // plain value parameters are writable locals
      }
    }
    if (p->type && p->type->isArrayParam() && binding == BindingMode::Value) {
      error(diag::ArrayShape,
            "erased-shape array parameters must be reference parameters (§9.1 [5])",
            p->decl->span);
    }
    if (!paramNames.insert(p->decl->name).second) {
      error(diag::Redefinition, "duplicate parameter name '" + p->decl->name + "'", p->decl->span);
    }
    if (!fn->functionScope->declares(p->decl->name)) {
      fn->functionScope->add(p->decl);
    }
  }

  // Result type.
  const ParsedType* resultPt = nullptr;
  for (ParseOutput* po : parseOutputs_) {
    auto found = po->pendingFuncResults.find(fn);
    if (found != po->pendingFuncResults.end()) {
      resultPt = found->second.get();
      break;
    }
  }
  if (fn->isConstructor) {
    fn->result = {bty_.Void, ResultMode::Value};
    fn->resultTypeExplicit = false;
  } else if (resultPt) {
    fn->resultTypeExplicit = true;
    if (resultPt->kind == ParsedType::RefT) {
      const Type* obj = resolveTypeExpr(*resultPt, false);
      if (resultPt->constSuffix) {
        error(diag::TypeMismatch, "'&T const' is only valid as a parameter type (§7.1)",
              resultPt->span);
        fn->result = {obj, ResultMode::Value};
      } else if (resultPt->constPrefix) {
        fn->result = {obj, ResultMode::ReadOnlyBorrow};
      } else {
        fn->result = {obj, ResultMode::MutableBorrow};
      }
    } else {
      const Type* t = resolveTypeExpr(*resultPt, false);
      fn->result = {t, ResultMode::Value};
    }
  } else {
    fn->resultTypeExplicit = false;
    fn->result = {nullptr, ResultMode::Value}; // inferred from returns in bodies
  }

  if (fn->isGenerator()) {
    if (!fn->resultTypeExplicit) {
      error(diag::YieldRule,
            "generators must declare their element type explicitly (§12.3 [1], S-32)",
            fn->decl->span);
    } else if (fn->result.type->isVoid()) {
      error(diag::YieldRule, "generator element types must not be void (§12.3 [1])",
            fn->decl->span);
    }
  }
}

void Sema::resolveLocalSignature(VarDecl* var, SourceRange span) {
  const ParsedType* pt = nullptr;
  for (ParseOutput* po : parseOutputs_) {
    auto found = po->pendingVarTypes.find(var);
    if (found != po->pendingVarTypes.end()) {
      pt = found->second.get();
      break;
    }
  }
  if (!pt) return; // inferred from initializer
  const Type* type = nullptr;
  BindingMode binding = BindingMode::Value;
  bool objReadonly = false;
  if (resolveParsedType(*pt, &type, &binding, &objReadonly, /*paramContext=*/false, span)) {
    var->type = type;
    var->binding = binding;
    var->objectReadonly = objReadonly;
  }
}

void Sema::processDeclarations() {
  // Register top-level declarations and resolve module-level types.
  for (std::size_t i = 0; i < userModules_.size(); ++i) {
    ModuleInfo* module = userModules_[i];
    curModule_ = module;
    declareTopLevel(module);

    // Type aliases first (they may reference each other and classes).
    for (Decl* d : module->decls) {
      if (d->kind != Decl::Kind::TypeAlias) continue;
      const ParsedType* pt = nullptr;
      for (ParseOutput* po : parseOutputs_) {
        auto found = po->pendingAliasTypes.find(d->alias);
        if (found != po->pendingAliasTypes.end()) {
          pt = found->second.get();
          break;
        }
      }
      if (!pt) continue;
      d->alias->canonicalType = resolveTypeExpr(*pt, false);
    }

    // Class member types and signatures.
    for (Decl* d : module->decls) {
      if (d->kind != Decl::Kind::Class) continue;
      ClassDecl* klass = d->klass;
      curClass_ = klass;
      for (Decl* m : klass->members) {
        m->module = module;
        if (m->kind == Decl::Kind::Var) {
          const ParsedType* pt = nullptr;
          for (ParseOutput* po : parseOutputs_) {
            auto found = po->pendingVarTypes.find(m->var);
            if (found != po->pendingVarTypes.end()) {
              pt = found->second.get();
              break;
            }
          }
          if (pt) {
            const Type* type = nullptr;
            BindingMode binding = BindingMode::Value;
            bool objReadonly = false;
            bool isStatic = m->var->storage == Storage::StaticField;
            if (resolveParsedType(*pt, &type, &binding, &objReadonly,
                                  /*paramContext=*/false, m->span)) {
              if (type->isArrayParam()) {
                error(diag::ArrayShape,
                      "erased-shape arrays are only valid as reference parameters (§9.1 [5])",
                      m->span);
              } else {
                m->var->type = type;
                m->var->binding = binding;
                m->var->objectReadonly = objReadonly;
              }
            }
            if (isStatic && binding != BindingMode::Value) {
              error(diag::TypeMismatch, "static fields cannot be references (§11.6 [4])", m->span);
            }
          }
          m->scope = module->scope;
        } else if (m->kind == Decl::Kind::Func) {
          m->scope = module->scope;
          if (m->func->isAsync() && containsYieldExpr(m->func->body)) {
            m->func->execution = ExecutionKind::Generator;
          }
          resolveFunctionSignature(m->func, module);
        }
      }
      curClass_ = nullptr;
    }

    // Module-level functions.
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func) {
        if (d->func->isAsync() && containsYieldExpr(d->func->body)) {
          d->func->execution = ExecutionKind::Generator;
        }
        resolveFunctionSignature(d->func, module);
      } else if (d->kind == Decl::Kind::Var) {
        resolveLocalSignature(d->var, d->span);
      }
    }

    // Out-of-class member definitions: resolve signatures now, merge later.
    ParseOutput* po = parseOutputs_[i];
    for (auto& [parts, fn] : po->methodDefinitions) {
      ModuleInfo* defModule = module;
      (void)defModule;
      resolveFunctionSignature(fn, module);
      std::vector<Decl*> classes = module->scope->find(parts[0]);
      ClassDecl* owner = nullptr;
      for (Decl* c : classes) {
        if (c->kind == Decl::Kind::Class) owner = c->klass;
      }
      if (!owner) {
        error(diag::UndeclaredName,
              "member function definition for unknown class '" + parts[0] + "'", fn->decl->span);
        continue;
      }
      pendingMethodDefs_.emplace_back(owner, fn);
    }
  }
  curModule_ = nullptr;
  mergeMethodDefinitions();
}

static bool sameSignature(FuncDecl* a, FuncDecl* b) {
  // Signature = parameter type list (object types + Value-vs-Alias), plus
  // return type; the three reference shapes do not differ (§7.1 [1], §8.2 [1]).
  if (a->params.size() != b->params.size()) return false;
  for (std::size_t i = 0; i < a->params.size(); ++i) {
    const Type* ta = a->params[i]->type;
    const Type* tb = b->params[i]->type;
    if (ta != tb) return false;
    bool aliasA = a->params[i]->binding != BindingMode::Value;
    bool aliasB = b->params[i]->binding != BindingMode::Value;
    if (aliasA != aliasB) return false;
  }
  if (a->result.type != b->result.type) return false;
  if (a->result.mode != b->result.mode) return false;
  return true;
}

void Sema::mergeMethodDefinitions() {
  for (auto& [klass, def] : pendingMethodDefs_) {
    FuncDecl* match = nullptr;
    for (Decl* m : klass->members) {
      if (m->kind != Decl::Kind::Func) continue;
      FuncDecl* cand = m->func;
      if (cand->isConstructor != def->isConstructor) continue;
      if (sameSignature(cand, def)) {
        match = cand;
        break;
      }
    }
    if (!match) {
      error(diag::ClassMember,
            "out-of-class definition of '" + klass->decl->name + "::" + def->decl->name +
                "' does not match any member declaration (§10.3 [6])",
            def->decl->span);
      continue;
    }
    if (match->body) {
      error(diag::Redefinition,
            "member function '" + klass->decl->name + "::" + def->decl->name +
                "' already has a definition",
            def->decl->span,
            {Diagnostic{Severity::Note, "", "previous definition is here", match->decl->span, {}}});
      continue;
    }
    match->body = def->body;
    match->decl->span = def->decl->span; // span selects the definition (契约 §5.3)
    checkedFunctions_[def] = true;       // skip the def node itself in later passes
  }
}

// ---------------------------------------------------------------------------
// Pass 4: classes.
// ---------------------------------------------------------------------------

void Sema::resolveBaseClasses() {
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind != Decl::Kind::Class) continue;
      ClassDecl* klass = d->klass;
      auto it = std::find_if(parseOutputs_.begin(), parseOutputs_.end(),
                             [&](ParseOutput* po) { return po->module == module; });
      if (it == parseOutputs_.end()) continue;
      auto baseIt = (*it)->pendingBaseNames.find(klass);
      if (baseIt == (*it)->pendingBaseNames.end() || baseIt->second.empty()) continue;
      const auto& parts = baseIt->second;
      std::vector<Decl*> found = module->scope->find(parts[0]);
      ClassDecl* base = nullptr;
      for (Decl* f : found) {
        if (f->kind == Decl::Kind::Class) base = f->klass;
      }
      // Base may come from an imported module (qualified base name).
      if (!base && parts.size() >= 2) {
        for (ModuleInfo* imp : module->imports) {
          if (imp->moduleName == parts[0] || imp->packageName == parts[0]) {
            for (Decl* f : lookupInModule(imp, parts.back())) {
              if (f->kind == Decl::Kind::Class) base = f->klass;
            }
          }
        }
      }
      if (!base) {
        error(diag::UndeclaredName, "unknown base class '" + parts[0] + "'", d->span);
        continue;
      }
      if (base == klass || classDerivesFrom(base, klass)) {
        error(diag::Inheritance, "inheritance must not form a cycle (§10.5 [2])", d->span);
        continue;
      }
      klass->base.decl = base;
    }
  }
}

bool Sema::classDerivesFrom(ClassDecl* klass, ClassDecl* base) const {
  ClassDecl* c = klass;
  while (c) {
    if (c == base) return true;
    c = c->base.decl;
  }
  return false;
}

void Sema::processClasses() {
  resolveBaseClasses();

  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind != Decl::Kind::Class) continue;
      ClassDecl* klass = d->klass;

      // Field name uniqueness across the chain (§10.3 [1]).
      std::set<std::string> seenFields;
      for (ClassDecl* c = klass; c; c = c->base.decl) {
        for (Decl* m : c->members) {
          if (m->kind != Decl::Kind::Var) continue;
          if (m->var->storage != Storage::InstanceField) continue;
          if (!seenFields.insert(m->name).second) {
            error(diag::ClassMember,
                  "field name '" + m->name + "' is already used in the inheritance chain (§10.3 [1])",
                  m->span);
          }
        }
      }
      // Field vs method name collision inside the same class.
      std::set<std::string> fieldNames, methodNames;
      for (Decl* m : klass->members) {
        if (m->kind == Decl::Kind::Var) fieldNames.insert(m->name);
        if (m->kind == Decl::Kind::Func) methodNames.insert(m->name);
      }
      for (const std::string& f : fieldNames) {
        if (methodNames.count(f)) {
          error(diag::ClassMember,
                "member name '" + f + "' is used both as a field and as a method",
                d->span);
        }
      }
    }
  }

  // Override validation, field initializers, constructors, hooks.
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind != Decl::Kind::Class) continue;
      ClassDecl* klass = d->klass;
      validateOverrides(klass);
      curClass_ = klass;
      checkFieldInitializers(klass);
      curClass_ = nullptr;
      ensureDefaultConstructor(klass);
      checkConstructorSuperCalls(klass);
      checkHookSignatures(klass);
    }
  }
}

std::vector<FuncDecl*> Sema::collectMethods(ClassDecl* klass, bool includeStatic) const {
  std::vector<FuncDecl*> out;
  for (Decl* m : klass->members) {
    if (m->kind != Decl::Kind::Func) continue;
    if (!includeStatic && m->func->isStatic) continue;
    out.push_back(m->func);
  }
  return out;
}

void Sema::checkFieldInitializers(ClassDecl* klass) {
  ModuleInfo* module = klass->decl->module;
  ClassDecl* savedClass = curClass_;
  ModuleInfo* savedModule = curModule_;
  Scope* savedScope = curScope_;
  FuncDecl* savedFunc = curFunc_;
  curClass_ = klass;
  curModule_ = module;
  curFunc_ = nullptr;
  curScope_ = module ? module->scope : packageScope_;

  for (Decl* m : klass->members) {
    if (m->kind != Decl::Kind::Var) continue;
    VarDecl* field = m->var;
    if (field->storage != Storage::InstanceField || !field->initializer) continue;
    // Instance member references in field initializers require the shared
    // initializer_self context (契约 §13.2).
    ensureInitializerSelf(klass);
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    if (field->type) {
      field->initializer = checkExprWithTarget(field->initializer, field->type, true);
    } else {
      Expr* init = checkExpr(field->initializer, true);
      field->type = init->info.type->isVoid() ? bty_.Void : init->info.type;
      field->initializer = init;
    }
    noneAllowed_ = savedNone;
  }

  curClass_ = savedClass;
  curModule_ = savedModule;
  curScope_ = savedScope;
  curFunc_ = savedFunc;
}

FuncDecl* Sema::resolveMethodCall(ClassDecl* staticType, const std::string& name,
                                  SourceRange span, bool* isPrivateCall) {
  // Member lookup uses shadowing: the first level in the chain with the name
  // forms the candidate set; more distant overloads are hidden (§8.2 [3]).
  for (ClassDecl* c = staticType; c; c = c->base.decl) {
    std::vector<FuncDecl*> candidates;
    for (Decl* m : c->members) {
      if (m->kind == Decl::Kind::Func && m->name == name) candidates.push_back(m->func);
    }
    if (!candidates.empty()) {
      if (isPrivateCall) *isPrivateCall = (candidates[0]->decl->visibility == Visibility::Private);
      return candidates[0]; // single candidate: exact resolution happens via overload
    }
  }
  error(diag::UndeclaredName,
        "class '" + staticType->decl->name + "' has no member function '" + name + "'", span);
  return nullptr;
}

void Sema::validateOverrides(ClassDecl* klass) {
  for (Decl* m : klass->members) {
    if (m->kind != Decl::Kind::Func) continue;
    FuncDecl* fn = m->func;
    if (fn->isConstructor) {
      if (fn->overrideWritten) {
        error(diag::OverrideMismatch, "constructors cannot be marked 'override'", m->span);
      }
      continue;
    }
    if (fn->isStatic) {
      if (fn->overrideWritten) {
        error(diag::OverrideMismatch, "static members do not participate in overriding (§10.5 [4])",
              m->span);
      }
      continue;
    }
    if (fn->decl->visibility == Visibility::Private && fn->overrideWritten) {
      error(diag::OverrideMismatch, "private members do not participate in overriding (§10.5 [4])",
            m->span);
    }

    // Find the first level in the chain with the same name (shadowing).
    FuncDecl* overridden = nullptr;
    bool nameExists = false;
    for (ClassDecl* c = klass->base.decl; c; c = c->base.decl) {
      std::vector<FuncDecl*> level;
      for (Decl* b : c->members) {
        if (b->kind == Decl::Kind::Func && b->name == m->name) level.push_back(b->func);
      }
      if (level.empty()) continue;
      nameExists = true;
      for (FuncDecl* cand : level) {
        if (cand->decl->visibility == Visibility::Private) continue; // not overridable
        if (cand->isStatic) continue;
        if (sameSignature(cand, fn)) {
          overridden = cand;
          break;
        }
      }
      break; // shadowing: only the first level counts
    }

    if (overridden) {
      if (!fn->overrideWritten) {
        error(diag::OverrideMismatch,
              "overriding '" + m->name + "' requires the 'override' modifier (§10.5 [4])",
              m->span,
              {Diagnostic{Severity::Note, "", "base declaration is here", overridden->decl->span, {}}});
      } else {
        fn->overrides = overridden;
        if (overridden->execution != fn->execution) {
          error(diag::OverrideMismatch,
                "override must keep the same 'async' modifier as the overridden method (§8.2 [4])",
                m->span);
        }
      }
    } else if (fn->overrideWritten) {
      if (nameExists) {
        error(diag::OverrideMismatch,
              "'override' marked method has a different signature than the base member "
              "(same name, different signature is shadowing, not overriding, §8.2 [4])",
              m->span);
      } else {
        error(diag::OverrideMismatch,
              "'override' marked method does not override any accessible base member",
              m->span);
      }
    }
  }
}

FuncDecl* Sema::findNoArgConstructor(ClassDecl* klass) {
  if (klass->synthesizedCtor) return klass->synthesizedCtor;
  for (Decl* m : klass->members) {
    if (m->kind == Decl::Kind::Func && m->func->isConstructor &&
        m->func->params.empty() &&
        m->func->decl->visibility != Visibility::Private) {
      return m->func;
    }
  }
  return nullptr;
}

void Sema::ensureInitializerSelf(ClassDecl* klass) {
  if (klass->initializerSelf) return;
  ModuleInfo* module = klass->decl->module;
  Decl* d = ctx.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->name = "self";
  d->span = klass->decl->span;
  d->synthesized = true;
  d->module = module;
  d->ownerClass = klass;
  d->visibility = Visibility::Private;
  VarDecl* var = ctx.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->type = pool_.classType(klass);
  var->storage = Storage::Parameter;
  var->binding = BindingMode::Value;
  var->paramRole = ParameterRole::Self;
  var->bindingReadonly = false;
  klass->initializerSelf = var;
}

void Sema::ensureDefaultConstructor(ClassDecl* klass) {
  bool hasCtor = false;
  for (Decl* m : klass->members) {
    if (m->kind == Decl::Kind::Func && m->func->isConstructor) hasCtor = true;
  }
  if (hasCtor) return;

  FuncDecl* baseCtor = nullptr;
  if (klass->base.decl) {
    ensureDefaultConstructor(klass->base.decl);
    baseCtor = findNoArgConstructor(klass->base.decl);
    if (!baseCtor) {
      error(diag::CtorRule,
            "class '" + klass->decl->name + "' has no constructor and its base class '" +
                klass->base.decl->decl->name +
                "' has no accessible no-argument constructor; declare a constructor "
                "with an explicit super call (§10.4 [5])",
            klass->decl->span);
      return;
    }
  }

  // Synthesize the implicit no-arg constructor (§10.4 [5], 契约 §13.3).
  ModuleInfo* module = klass->decl->module;
  ensureInitializerSelf(klass);
  Decl* d = ctx.make<Decl>();
  d->kind = Decl::Kind::Func;
  d->name = "__constructor__";
  d->span = klass->decl->span;
  d->synthesized = true;
  d->module = module;
  d->ownerClass = klass;
  d->visibility = Visibility::Public;
  FuncDecl* fn = ctx.make<FuncDecl>();
  fn->decl = d;
  d->func = fn;
  fn->isConstructor = true;
  fn->execution = ExecutionKind::Sync;
  fn->linkage = Linkage::Internal;
  fn->result = {bty_.Void, ResultMode::Value};
  fn->resultTypeExplicit = false;
  fn->selfParam = klass->initializerSelf;
  fn->functionScope = makeScope(ScopeKind::Function, module ? module->scope : packageScope_, module);

  Block* body = ctx.make<Block>();
  body->kind = ExprKind::Block;
  body->span = klass->decl->span;
  body->synthesized = true;
  body->scope = makeScope(ScopeKind::Block, fn->functionScope, module);
  if (baseCtor) {
    DeclRef* selfRef = ctx.make<DeclRef>();
    selfRef->kind = ExprKind::DeclRef;
    selfRef->var = klass->initializerSelf;
    selfRef->span = klass->decl->span;
    selfRef->synthesized = true;
    selfRef->info.type = klass->initializerSelf->type;
    selfRef->info.category = Category::Place;
    selfRef->info.access = {true, true, true};
    selfRef->info.borrow = factForPlace(selfRef);
    Expr* selfVal = wrapRead(selfRef);
    Call* superCall = ctx.make<Call>();
    superCall->kind = ExprKind::Call;
    superCall->callee = baseCtor;
    superCall->dispatch = DispatchKind::Super;
    superCall->callScope = makeScope(ScopeKind::FullExpression, body->scope, module);
    superCall->receiver = selfVal;
    superCall->receiverEffect = ParameterEffectKind::None;
    superCall->span = klass->decl->span;
    superCall->synthesized = true;
    superCall->info.type = bty_.Void;
    superCall->info.category = Category::Void;
    ExprStmt* stmt = ctx.make<ExprStmt>();
    stmt->kind = StmtKind::ExprStmt;
    stmt->expr = superCall;
    stmt->span = superCall->span;
    stmt->synthesized = true;
    body->statements.push_back(stmt);
  }
  body->info.type = bty_.Void;
  body->info.category = Category::Void;
  fn->body = body;
  klass->synthesizedCtor = fn;
}

void Sema::checkConstructorSuperCalls(ClassDecl* klass) {
  if (!klass->base.decl) return;
  for (Decl* m : klass->members) {
    if (m->kind != Decl::Kind::Func || !m->func->isConstructor) continue;
    FuncDecl* ctor = m->func;
    if (!ctor->body) continue;
    bool firstIsSuper = false;
    if (!ctor->body->statements.empty()) {
      const Stmt* first = ctor->body->statements.front();
      if (first->kind == StmtKind::ExprStmt) {
        const Expr* e = static_cast<const ExprStmt*>(first)->expr;
        if (e->kind == ExprKind::Call) {
          const Call* c = static_cast<const Call*>(e);
          firstIsSuper = c->dispatch == DispatchKind::Super && c->callee->isConstructor;
        } else if (e->kind == ExprKind::CallSite) {
          const CallSite* call = static_cast<const CallSite*>(e);
          if (call->callee && call->callee->kind == ExprKind::Field) {
            const Field* field = static_cast<const Field*>(call->callee);
            firstIsSuper = field->member == "__constructor__" && field->object &&
                           field->object->kind == ExprKind::Name &&
                           static_cast<const Name*>(field->object)->parts.size() == 1 &&
                           static_cast<const Name*>(field->object)->parts[0] == "super";
          }
        }
      }
    }
    if (!firstIsSuper) {
      error(diag::CtorRule,
            "constructor of derived class '" + klass->decl->name +
                "' must explicitly call 'super.__constructor__(...);' as its first "
                "statement (§10.4 [4])",
            ctor->decl->span);
    }
  }
}

void Sema::checkHookSignatures(ClassDecl* klass) {
  for (Decl* m : klass->members) {
    if (m->kind != Decl::Kind::Func) continue;
    FuncDecl* fn = m->func;
    if (fn->decl->name == "__to_string__") {
      if (!fn->params.empty() || !fn->result.type->isString() || fn->isStatic ||
          fn->execution != ExecutionKind::Sync) {
        error(diag::ClassMember,
              "hook '__to_string__' must be a non-static synchronous member function "
              "with no parameters returning string (§10.6 [2])",
              m->span);
      }
    }
    if (fn->decl->name == "__constructor__" && !fn->isConstructor) {
      error(diag::ClassMember,
            "identifiers may not be named '__constructor__' (§10.4 [1], 附录 A.5)",
            m->span);
    }
  }
}

// ---------------------------------------------------------------------------
// Pass 5: constants (package-level const, static fields).
// ---------------------------------------------------------------------------

bool Sema::constEval(Expr* e, ConstValue* out) {
  if (!e) return false;
  switch (e->kind) {
    case ExprKind::IntLit: {
      IntLit* lit = static_cast<IntLit*>(e);
      if (lit->raw > 2147483647ull) return false;
      out->valid = true;
      out->isInt = true;
      out->i = static_cast<std::int64_t>(lit->value);
      return true;
    }
    case ExprKind::FloatLit: {
      out->valid = true;
      out->isInt = false;
      out->f = static_cast<FloatLit*>(e)->value;
      return true;
    }
    case ExprKind::BoolLit:
      out->valid = true;
      out->b = static_cast<BoolLit*>(e)->value;
      return true;
    case ExprKind::CharLit:
      out->valid = true;
      out->c = static_cast<CharLit*>(e)->value;
      return true;
    case ExprKind::DeclRef: {
      VarDecl* var = static_cast<DeclRef*>(e)->var;
      if (var->storage != Storage::GlobalConstant && var->storage != Storage::StaticField) {
        return false;
      }
      return constEval(var->initializer, out);
    }
    case ExprKind::Convert: {
      Convert* c = static_cast<Convert*>(e);
      ConstValue v;
      if (!constEval(c->operand, &v)) return false;
      out->valid = true;
      switch (c->convKind) {
        case ConversionKind::CharToInt:
          out->isInt = true;
          out->i = v.c;
          return true;
        case ConversionKind::IntToFloat:
          out->isInt = false;
          out->f = static_cast<double>(v.i);
          return true;
        case ConversionKind::FloatToInt:
          if (v.isInt) return false;
          if (!(v.f >= -2147483648.0 && v.f <= 2147483647.0)) return false; // trap domain
          out->isInt = true;
          out->i = static_cast<std::int64_t>(v.f);
          return true;
        case ConversionKind::IntToChar:
          if (v.i < 0 || v.i > 255) return false;
          out->c = static_cast<std::uint8_t>(v.i);
          return true;
        default:
          return false;
      }
    }
    case ExprKind::Unary: {
      Unary* u = static_cast<Unary*>(e);
      ConstValue v;
      if (!constEval(u->operand, &v)) return false;
      out->valid = true;
      if (u->op == UnaryOpK::Negate && v.isInt) {
        out->isInt = true;
        out->i = -v.i;
        return true;
      }
      if (u->op == UnaryOpK::Not) {
        out->b = !v.b;
        return true;
      }
      if (u->op == UnaryOpK::Plus) {
        *out = v;
        return true;
      }
      return false;
    }
    case ExprKind::Binary: {
      Binary* b = static_cast<Binary*>(e);
      ConstValue l, r;
      if (!constEval(b->lhs, &l) || !constEval(b->rhs, &r)) return false;
      out->valid = true;
      bool bothInt = l.isInt && r.isInt;
      auto arith = [&](auto op) -> bool {
        if (bothInt) {
          out->isInt = true;
          out->i = static_cast<std::int64_t>(op(l.i, r.i));
          return true;
        }
        double lf = l.isInt ? static_cast<double>(l.i) : l.f;
        double rf = r.isInt ? static_cast<double>(r.i) : r.f;
        out->isInt = false;
        out->f = op(lf, rf);
        return true;
      };
      switch (b->op) {
        case BinaryOpK::Add: return arith([](auto a, auto c) { return a + c; });
        case BinaryOpK::Subtract: return arith([](auto a, auto c) { return a - c; });
        case BinaryOpK::Multiply: return arith([](auto a, auto c) { return a * c; });
        case BinaryOpK::Divide:
          if (bothInt && r.i == 0) return false; // trap domain
          return arith([](auto a, auto c) { return a / c; });
        case BinaryOpK::Remainder:
          if (!bothInt || r.i == 0) return false;
          out->isInt = true;
          out->i = l.i % r.i;
          return true;
        case BinaryOpK::Less: out->b = bothInt ? (l.i < r.i) : (l.isInt ? l.i : l.f) < (r.isInt ? r.i : r.f); return true;
        case BinaryOpK::Greater: out->b = bothInt ? (l.i > r.i) : (l.isInt ? l.i : l.f) > (r.isInt ? r.i : r.f); return true;
        case BinaryOpK::LessEqual: out->b = bothInt ? (l.i <= r.i) : (l.isInt ? l.i : l.f) <= (r.isInt ? r.i : r.f); return true;
        case BinaryOpK::GreaterEqual: out->b = bothInt ? (l.i >= r.i) : (l.isInt ? l.i : l.f) >= (r.isInt ? r.i : r.f); return true;
        case BinaryOpK::Equal:
          if (l.isInt != r.isInt) return false;
          out->b = l.isInt ? l.i == r.i : (l.b == r.b ? l.b : l.f == r.f);
          return true;
        case BinaryOpK::NotEqual:
          if (l.isInt != r.isInt) return false;
          out->b = l.isInt ? l.i != r.i : (l.b != r.b ? true : l.f != r.f);
          return true;
        case BinaryOpK::And: out->b = l.b && r.b; return true;
        case BinaryOpK::Or: out->b = l.b || r.b; return true;
        case BinaryOpK::Xor: out->b = l.b != r.b; return true;
        default:
          return false;
      }
    }
    default:
      return false;
  }
}

void Sema::processConstants() {
  auto checkOne = [&](VarDecl* var, SourceRange span) {
    if (!var->initializer) return;
    Expr* init = checkExprWithTarget(var->initializer, var->type, true);
    var->initializer = init;
    ConstValue v;
    bool constOk = constEval(init, &v);
    if (!constOk) {
      // Array and string literals are also static-storage constants.
      bool literalOk = false;
      if (init->kind == ExprKind::StringLit) literalOk = true;
      if (init->kind == ExprKind::ArrayLit) {
        ArrayLit* lit = static_cast<ArrayLit*>(init);
        literalOk = true;
        for (Expr* el : lit->elements) {
          ConstValue ev;
          if (!constEval(el, &ev)) {
            literalOk = false;
            break;
          }
        }
      }
      if (!literalOk) {
        error(diag::NotConstant,
              "initializer must be a compile-time constant expression (literals, "
              "constant names, their operations and explicit conversions; no calls, "
              "constructions, await or yield) (§6.1 [3])",
              span);
      }
    }
  };
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Var && d->var->storage == Storage::GlobalConstant) {
        checkOne(d->var, d->span);
      }
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Var && m->var->storage == Storage::StaticField) {
            checkOne(m->var, m->span);
          }
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Pass 6: bodies.
// ---------------------------------------------------------------------------

static bool containsYieldExpr(Expr* e);

static bool containsYieldBlock(Block* block) {
  if (!block) return false;
  for (Stmt* stmt : block->statements) {
    if (!stmt) continue;
    if (stmt->kind == StmtKind::Yield) return true;
    switch (stmt->kind) {
      case StmtKind::While:
        if (containsYieldBlock(static_cast<WhileStmt*>(stmt)->body)) return true;
        break;
      case StmtKind::ForRange:
        if (containsYieldBlock(static_cast<ForRangeStmt*>(stmt)->body)) return true;
        break;
      case StmtKind::ForEach:
        if (containsYieldBlock(static_cast<ForEachStmt*>(stmt)->body)) return true;
        break;
      case StmtKind::ExprStmt:
        if (containsYieldExpr(static_cast<ExprStmt*>(stmt)->expr)) return true;
        break;
      default:
        break;
    }
  }
  return containsYieldExpr(block->tail);
}

static bool containsYieldExpr(Expr* e) {
  if (!e) return false;
  switch (e->kind) {
    case ExprKind::Block:
      return containsYieldBlock(static_cast<Block*>(e));
    case ExprKind::If: {
      auto* i = static_cast<If*>(e);
      return containsYieldBlock(i->thenBlock) || containsYieldExpr(i->elseBranch);
    }
    case ExprKind::Match: {
      auto* m = static_cast<Match*>(e);
      for (const MatchArm& arm : m->arms) {
        if (containsYieldBlock(arm.body)) return true;
      }
      return containsYieldBlock(m->elseBlock);
    }
    default:
      return false;
  }
}

void Sema::processBodies() {
  for (ModuleInfo* module : userModules_) {
    curModule_ = module;
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func && d->func->body) {
        checkFunctionBody(d->func);
      }
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Func && m->func->body) {
            checkFunctionBody(m->func);
          }
        }
        if (d->klass->synthesizedCtor && d->klass->synthesizedCtor->body) {
          checkFunctionBody(d->klass->synthesizedCtor);
        }
      }
    }
  }
  curModule_ = nullptr;
}

void Sema::checkFunctionBody(FuncDecl* fn) {
  if (checkedFunctions_.count(fn)) return;
  checkedFunctions_[fn] = true;
  if (!fn->body) return;
  // §11.5: top-level declarations are exported by default. Public/protected
  // members of exported classes also remain externally reachable.
  if (fn->linkage == Linkage::Internal) {
    bool exported = fn->decl->visibility != Visibility::Private;
    for (ClassDecl* owner = fn->decl->ownerClass; owner; owner = owner->decl->ownerClass)
      exported = exported && owner->decl->visibility != Visibility::Private;
    if (exported) fn->linkage = Linkage::Exported;
  }
  stats_.functions++;

  FuncDecl* savedFunc = curFunc_;
  ClassDecl* savedClass = curClass_;
  Scope* savedScope = curScope_;
  Scope* savedTaskOwner = curTaskOwnerScope_;
  ModuleInfo* savedModule = curModule_;

  curFunc_ = fn;
  curClass_ = fn->decl ? fn->decl->ownerClass : nullptr;
  curModule_ = fn->decl ? fn->decl->module : curModule_;
  curTaskOwnerScope_ = fn->functionScope;

  // Self parameter for instance methods / constructors.
  if (curClass_ && !fn->isStatic && !fn->selfParam) {
    fn->selfParam = curClass_->initializerSelf;
    if (!fn->selfParam) ensureInitializerSelf(curClass_);
    fn->selfParam = curClass_->initializerSelf;
  }
  if (fn->selfParam) {
    fn->selfParam->decl->scope = fn->functionScope;
  }
  for (VarDecl* p : fn->params) {
    p->decl->scope = fn->functionScope;
  }

  curScope_ = fn->functionScope;
  if (!fn->body->scope) {
    fn->body->scope = makeScope(ScopeKind::Block, fn->functionScope, curModule_);
  }
  curTaskOwnerScope_ = fn->body->scope;
  checkStmtList(fn->body->statements, fn->body->scope);
  if (fn->body->tail) {
    fn->body->tail = checkExpr(fn->body->tail, /*valueContext=*/true);
  }
  // Block info is finalized in checkBlockExpr for expression blocks; fill the
  // function body block directly here.
  fn->body->info.type = bty_.Void;
  fn->body->info.category = Category::Void;
  fn->body->info.access = {true, false, false};
  fn->body->info.completion = Completion::MayComplete;
  computeBlockCompletion(fn->body);

  curFunc_ = savedFunc;
  curClass_ = savedClass;
  curScope_ = savedScope;
  curTaskOwnerScope_ = savedTaskOwner;
  curModule_ = savedModule;
}

} // namespace nova
