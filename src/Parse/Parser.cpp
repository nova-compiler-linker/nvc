#include "nova/Parse/Parser.h"

#include <initializer_list>
#include <utility>

namespace nova {

Parser::Parser(AstContext& ctx, const SourceManager& sm, FileIndex file,
               DiagnosticEngine& diags, std::string packageName, std::string moduleName)
    : ctx_(ctx),
      sm_(sm),
      file_(file),
      diags_(diags),
      packageName_(std::move(packageName)),
      moduleName_(std::move(moduleName)) {
  Lexer lexer(sm_, file_, diags_);
  toks_ = lexer.tokenize();
}

// ---------------------------------------------------------------------------
// Token helpers.
// ---------------------------------------------------------------------------

const Token& Parser::peek(std::size_t off) const {
  std::size_t i = pos_ + off;
  if (i >= toks_.size()) i = toks_.size() - 1;
  return toks_[i];
}

bool Parser::eatPunct(Punct p) {
  if (atPunct(p)) {
    ++pos_;
    return true;
  }
  return false;
}

bool Parser::eatKw(Kw k) {
  if (atKw(k)) {
    ++pos_;
    return true;
  }
  return false;
}

bool Parser::expectPunct(Punct p, const char* context) {
  if (eatPunct(p)) return true;
  errorAtCur(std::string("expected '") + punctSpelling(p) + "' " + context);
  return false;
}

bool Parser::expectKw(Kw k, const char* context) {
  if (eatKw(k)) return true;
  errorAtCur(std::string("expected '") + keywordSpelling(k) + "' " + context);
  return false;
}

bool Parser::expectIdentifier(const char* context, Token& out) {
  if (at(TokKind::Identifier)) {
    out = cur();
    ++pos_;
    return true;
  }
  errorAtCur(std::string("expected identifier ") + context);
  return false;
}

SourceRange Parser::prevRange() const {
  if (pos_ == 0) return SourceRange{file_, 0, 0};
  const Token& t = toks_[pos_ - 1];
  return SourceRange{file_, t.begin, t.end};
}

SourceRange Parser::tokSpan(const Token& t) const {
  return SourceRange{file_, t.begin, t.end};
}

void Parser::errorAtCur(std::string message) {
  error(std::move(message), tokSpan(cur()));
}

void Parser::error(std::string message, SourceRange r) {
  diags_.report(Severity::Error, diag::Syntax, std::move(message), r);
}

void Parser::syncTo(std::initializer_list<Punct> stops) {
  int depth = 0;
  while (cur().kind != TokKind::EndOfFile) {
    if (depth == 0) {
      for (Punct p : stops) {
        if (atPunct(p)) return;
      }
    }
    if (atPunct(Punct::LBrace) || atPunct(Punct::LParen) || atPunct(Punct::LBracket)) ++depth;
    if (atPunct(Punct::RBrace) || atPunct(Punct::RParen) || atPunct(Punct::RBracket)) {
      if (depth == 0) return;
      --depth;
    }
    ++pos_;
  }
}

// ---------------------------------------------------------------------------
// Module.
// ---------------------------------------------------------------------------

ParseOutput Parser::parseModule() {
  ModuleInfo* module = ctx_.make<ModuleInfo>();
  module->packageName = packageName_;
  module->moduleName = moduleName_;
  module->file = file_;
  out_.module = module;

  // All imports must come first (§11.3 [2]).
  while (atKw(Kw::Import)) {
    SourceRange span = tokSpan(cur());
    ++pos_;
    std::vector<std::string> parts;
    Token id;
    if (!expectIdentifier("after 'import'", id)) {
      syncTo({Punct::Semi});
      eatPunct(Punct::Semi);
      continue;
    }
    parts.push_back(id.text);
    while (eatPunct(Punct::ScopeRes)) {
      if (!expectIdentifier("after '::' in import", id)) break;
      parts.push_back(id.text);
    }
    span.end = prevRange().end;
    expectPunct(Punct::Semi, "after import declaration");
    out_.importDecls.emplace_back(std::move(parts), span);
  }

  parseTopLevel(module);
  return std::move(out_);
}

void Parser::parseTopLevel(ModuleInfo* module) {
  while (!at(TokKind::EndOfFile)) {
    bool isPrivate = eatKw(Kw::Private);
    Visibility vis = isPrivate ? Visibility::Private : Visibility::Public;

    if (atKw(Kw::Import)) {
      errorAtCur("'import' must appear before all other declarations (§11.3 [2])");
      ++pos_;
      syncTo({Punct::Semi});
      eatPunct(Punct::Semi);
      continue;
    }

    if (atKw(Kw::Async) || atKw(Kw::Function)) {
      bool isAsync = eatKw(Kw::Async);
      if (!expectKw(Kw::Function, isAsync ? "after 'async'" : "")) {
        syncTo({Punct::RBrace, Punct::Semi});
        continue;
      }
      Token nameTok;
      if (!expectIdentifier("after 'function'", nameTok)) {
        syncTo({Punct::RBrace, Punct::Semi});
        continue;
      }

      // Out-of-class member definition: function Class::method(...) { } (§10.3 [6]).
      if (atPunct(Punct::ScopeRes)) {
        ++pos_;
        Token cls, method;
        if (!expectIdentifier("class name in member function definition", cls) ||
            !expectPunct(Punct::ScopeRes, "in member function definition") ||
            !expectIdentifier("member function name", method)) {
          syncTo({Punct::RBrace, Punct::Semi});
          continue;
        }
        if (isPrivate) {
          error("member function definitions do not take visibility modifiers",
                tokSpan(nameTok));
        }
        Decl* d = ctx_.make<Decl>();
        d->kind = Decl::Kind::Func;
        d->name = method.text;
        d->span = tokSpan(nameTok);
        FuncDecl* fn = ctx_.make<FuncDecl>();
        fn->decl = d;
        d->func = fn;
        fn->execution = isAsync ? ExecutionKind::Async : ExecutionKind::Sync;
        if (method.text == "__constructor__") fn->isConstructor = true;
        parseParams(fn, fn->isConstructor);
        parseFunctionTail(fn, d, /*isMethod=*/true);
        out_.methodDefinitions.emplace_back(std::vector<std::string>{cls.text, method.text}, fn);
        continue;
      }

      Decl* d = ctx_.make<Decl>();
      d->kind = Decl::Kind::Func;
      d->name = nameTok.text;
      d->span = tokSpan(nameTok);
      d->visibility = vis;
      d->module = module;
      FuncDecl* fn = ctx_.make<FuncDecl>();
      fn->decl = d;
      d->func = fn;
      fn->execution = isAsync ? ExecutionKind::Async : ExecutionKind::Sync;
      parseParams(fn, /*isConstructor=*/false);
      parseFunctionTail(fn, d, /*isMethod=*/false);
      module->decls.push_back(d);
      continue;
    }

    if (atKw(Kw::Class)) {
      Decl* d = ctx_.make<Decl>();
      d->kind = Decl::Kind::Class;
      d->visibility = vis;
      d->module = module;
      parseClass(d);
      module->decls.push_back(d);
      continue;
    }

    if (atKw(Kw::Type)) {
      SourceRange start = tokSpan(cur());
      ++pos_;
      Token nameTok;
      if (!expectIdentifier("after 'type'", nameTok)) {
        syncTo({Punct::Semi});
        eatPunct(Punct::Semi);
        continue;
      }
      expectPunct(Punct::Assign, "in type alias");
      auto pt = parseType(/*paramContext=*/false);
      expectPunct(Punct::Semi, "after type alias");
      Decl* d = ctx_.make<Decl>();
      d->kind = Decl::Kind::TypeAlias;
      d->name = nameTok.text;
      d->span = tokSpan(nameTok);
      d->visibility = vis;
      d->module = module;
      TypeAliasDecl* alias = ctx_.make<TypeAliasDecl>();
      alias->decl = d;
      d->alias = alias;
      out_.pendingAliasTypes[alias] = std::move(pt);
      module->decls.push_back(d);
      (void)start;
      continue;
    }

    if (atKw(Kw::Const)) {
      ++pos_;
      Token nameTok;
      if (!expectIdentifier("after 'const'", nameTok)) {
        syncTo({Punct::Semi});
        eatPunct(Punct::Semi);
        continue;
      }
      expectPunct(Punct::Colon, "after constant name");
      auto pt = parseType(/*paramContext=*/false);
      expectPunct(Punct::Assign, "package-level constant requires an initializer");
      Expr* init = parseExpression();
      expectPunct(Punct::Semi, "after constant declaration");
      Decl* d = ctx_.make<Decl>();
      d->kind = Decl::Kind::Var;
      d->name = nameTok.text;
      d->span = tokSpan(nameTok);
      d->visibility = vis;
      d->module = module;
      VarDecl* var = ctx_.make<VarDecl>();
      var->decl = d;
      d->var = var;
      var->storage = Storage::GlobalConstant;
      var->binding = BindingMode::Value;
      var->bindingReadonly = true;
      var->initializer = init;
      out_.pendingVarTypes[var] = std::move(pt);
      module->decls.push_back(d);
      continue;
    }

    if (atKw(Kw::Let)) {
      errorAtCur("package scope allows only 'import', function, class, 'type' and "
                 "'const' declarations; no mutable 'let' (§6.1 [5], §2.2 [2])");
      ++pos_;
      syncTo({Punct::Semi});
      eatPunct(Punct::Semi);
      continue;
    }

    errorAtCur("expected a top-level declaration");
    ++pos_;
    syncTo({Punct::Semi, Punct::RBrace});
    eatPunct(Punct::Semi);
  }
}

// ---------------------------------------------------------------------------
// Functions and parameters.
// ---------------------------------------------------------------------------

void Parser::parseParams(FuncDecl* fn, bool isConstructor) {
  (void)isConstructor;
  expectPunct(Punct::LParen, "after function name");
  if (!atPunct(Punct::RParen)) {
    for (;;) {
      Token nameTok;
      if (!expectIdentifier("in parameter list", nameTok)) break;
      if (!expectPunct(Punct::Colon, "after parameter name")) break;
      auto pt = parseType(/*paramContext=*/true);
      Decl* d = ctx_.make<Decl>();
      d->kind = Decl::Kind::Var;
      d->name = nameTok.text;
      d->span = tokSpan(nameTok);
      VarDecl* var = ctx_.make<VarDecl>();
      var->decl = d;
      d->var = var;
      var->storage = Storage::Parameter;
      out_.pendingVarTypes[var] = std::move(pt);
      fn->params.push_back(var);
      if (!eatPunct(Punct::Comma)) break;
    }
  }
  expectPunct(Punct::RParen, "to close parameter list");
}

void Parser::parseFunctionTail(FuncDecl* fn, Decl* decl, bool isMethod) {
  if (eatPunct(Punct::Arrow)) {
    if (fn->isConstructor) {
      errorAtCur("constructors must not declare a return type (§10.4 [1])");
      parseType(false); // consume for recovery
    } else {
      auto pt = parseType(/*paramContext=*/false);
      out_.pendingFuncResults[fn] = std::move(pt);
      fn->resultTypeExplicit = true;
    }
  }
  if (atPunct(Punct::Semi)) {
    if (!isMethod) {
      error("function declarations at module scope require a body", prevRange());
    }
    ++pos_;
    return;
  }
  Block* body = parseBlock();
  fn->body = body;
  decl->span.end = prevRange().end;
}

// ---------------------------------------------------------------------------
// Classes.
// ---------------------------------------------------------------------------

void Parser::parseClass(Decl* decl) {
  expectKw(Kw::Class, "");
  Token nameTok;
  if (!expectIdentifier("after 'class'", nameTok)) {
    syncTo({Punct::RBrace});
    return;
  }
  decl->name = nameTok.text;
  decl->span = tokSpan(nameTok);

  ClassDecl* klass = ctx_.make<ClassDecl>();
  klass->decl = decl;
  decl->klass = klass;

  if (eatPunct(Punct::Inherit)) {
    Visibility access;
    if (atKw(Kw::Public)) access = Visibility::Public;
    else if (atKw(Kw::Protected)) access = Visibility::Protected;
    else if (atKw(Kw::Private)) access = Visibility::Private;
    else {
      errorAtCur("inheritance requires an explicit access specifier: "
                 "'<- public', '<- protected' or '<- private' (§10.5 [1])");
      access = Visibility::Public;
      if (at(TokKind::Identifier)) ++pos_;
    }
    ++pos_;
    std::vector<std::string> parts;
    Token id;
    if (expectIdentifier("after inheritance arrow", id)) {
      parts.push_back(id.text);
      while (eatPunct(Punct::ScopeRes)) {
        if (!expectIdentifier("after '::' in base class name", id)) break;
        parts.push_back(id.text);
      }
    }
    out_.pendingBaseNames[klass] = std::move(parts);
    klass->base.access = access;
  }

  expectPunct(Punct::LBrace, "after class header");
  while (!atPunct(Punct::RBrace) && !at(TokKind::EndOfFile)) {
    const auto before = pos_;
    parseMemberGroup(klass);
    if (pos_ == before) ++pos_; // malformed member: always make progress
  }
  expectPunct(Punct::RBrace, "to close class body");
  eatPunct(Punct::Semi); // optional trailing semicolon (§10.1 [3])
}

void Parser::parseMemberGroup(ClassDecl* klass) {
  Visibility vis;
  if (atKw(Kw::Public)) vis = Visibility::Public;
  else if (atKw(Kw::Protected)) vis = Visibility::Protected;
  else if (atKw(Kw::Private)) vis = Visibility::Private;
  else {
    errorAtCur("class members must be inside a 'public', 'protected' or 'private' "
               "access group (§10.2 [1])");
    if (atPunct(Punct::LBrace)) {
      ++pos_;
      while (!atPunct(Punct::RBrace) && !at(TokKind::EndOfFile)) {
        parseMember(klass, Visibility::Public);
      }
      expectPunct(Punct::RBrace, "to close access group");
    } else {
      ++pos_;
    }
    return;
  }
  ++pos_;
  if (!atPunct(Punct::LBrace)) {
    errorAtCur("expected '{' after class access specifier");
    syncTo({Punct::RBrace, Punct::Semi});
    eatPunct(Punct::Semi);
    return;
  }
  ++pos_;
  while (!atPunct(Punct::RBrace) && !at(TokKind::EndOfFile)) {
    const auto before = pos_;
    parseMember(klass, vis);
    if (pos_ == before) ++pos_; // a stray ';' or malformed token must not loop forever
  }
  expectPunct(Punct::RBrace, "to close access group");
}

void Parser::parseMember(ClassDecl* klass, Visibility vis) {
  bool isStatic = false;
  bool isOverride = false;
  bool isAsync = false;
  for (;;) {
    if (atKw(Kw::Static) && !isStatic && !isOverride && !isAsync) {
      isStatic = true;
      ++pos_;
      continue;
    }
    if (atKw(Kw::Override) && !isOverride && !isStatic && !isAsync) {
      isOverride = true;
      ++pos_;
      continue;
    }
    if (atKw(Kw::Async) && !isAsync && !isStatic && !isOverride) {
      isAsync = true;
      ++pos_;
      continue;
    }
    break;
  }

  if (atKw(Kw::Function)) {
    ++pos_;
    Token nameTok;
    if (!expectIdentifier("after 'function' in class body", nameTok)) {
      syncTo({Punct::RBrace, Punct::Semi});
      return;
    }
    Decl* d = ctx_.make<Decl>();
    d->kind = Decl::Kind::Func;
    d->ownerClass = klass;
    d->name = nameTok.text;
    d->span = tokSpan(nameTok);
    d->visibility = vis;
    FuncDecl* fn = ctx_.make<FuncDecl>();
    fn->decl = d;
    d->func = fn;
    fn->isStatic = isStatic;
    fn->overrideWritten = isOverride;
    fn->execution = isAsync ? ExecutionKind::Async : ExecutionKind::Sync;

    if (nameTok.text == "__constructor__") {
      fn->isConstructor = true;
      if (isStatic) errorAtCur("constructors cannot be static (§10.6 [1])");
      if (isOverride) errorAtCur("constructors cannot be marked 'override'");
      if (isAsync) errorAtCur("constructors cannot be async (§12.4 [2])");
      parseParams(fn, /*isConstructor=*/true);
      if (eatPunct(Punct::Arrow)) {
        errorAtCur("constructors must not declare a return type (§10.4 [1])");
        parseType(false);
      }
      fn->body = parseBlock();
      d->span.end = prevRange().end;
    } else {
      parseParams(fn, /*isConstructor=*/false);
      parseFunctionTail(fn, d, /*isMethod=*/true);
    }
    klass->members.push_back(d);
    return;
  }

  if (isOverride || isAsync) {
    errorAtCur("'override'/'async' can only modify member functions");
  }

  // Field or static field.
  bool isConst = eatKw(Kw::Const);
  Token nameTok;
  if (!expectIdentifier("in field declaration", nameTok)) {
    syncTo({Punct::RBrace, Punct::Semi});
    return;
  }
  expectPunct(Punct::Colon, "after field name");
  auto pt = parseType(/*paramContext=*/false);
  Expr* init = nullptr;
  if (eatPunct(Punct::Assign)) {
    init = parseExpression();
  } else if (isStatic) {
    errorAtCur("static fields require a constant initializer (§10.6 [1])");
  } else if (isConst) {
    errorAtCur("'const' fields must have a declaration initializer (§10.3 [2])");
  }
  expectPunct(Punct::Semi, "after field declaration");

  Decl* d = ctx_.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->ownerClass = klass;
  d->name = nameTok.text;
  d->span = tokSpan(nameTok);
  d->visibility = vis;
  VarDecl* var = ctx_.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->storage = isStatic ? Storage::StaticField : Storage::InstanceField;
  var->bindingReadonly = isConst;
  var->initializer = init;
  out_.pendingVarTypes[var] = std::move(pt);
  klass->members.push_back(d);
}

// ---------------------------------------------------------------------------
// Types.
// ---------------------------------------------------------------------------

std::unique_ptr<ParsedType> Parser::parseType(bool paramContext) {
  auto result = std::make_unique<ParsedType>();
  result->span = tokSpan(cur());
  if (eatKw(Kw::Const)) result->constPrefix = true;

  if (eatPunct(Punct::Amp)) {
    result->kind = ParsedType::RefT;
    result->elem = parseTypeElement(paramContext);
    if (eatKw(Kw::Const)) result->constSuffix = true;
    result->span.end = prevRange().end;
    return result;
  }

  auto core = parseTypeElement(paramContext);
  core->constPrefix = result->constPrefix; // bare "const T" (§7.1 [2])
  return core;
}

std::unique_ptr<ParsedType> Parser::parseTypeElement(bool paramContext) {
  auto result = std::make_unique<ParsedType>();
  result->span = tokSpan(cur());

  if (atKw(Kw::Bool) || atKw(Kw::Char) || atKw(Kw::Int) || atKw(Kw::Float) ||
      atKw(Kw::Void) || atKw(Kw::String)) {
    result->kind = ParsedType::BuiltinT;
    switch (cur().keyword) {
      case Kw::Bool: result->builtin = BuiltinKind::Bool; break;
      case Kw::Char: result->builtin = BuiltinKind::Char; break;
      case Kw::Int: result->builtin = BuiltinKind::Int; break;
      case Kw::Float: result->builtin = BuiltinKind::Float; break;
      case Kw::Void: result->builtin = BuiltinKind::Void; break;
      case Kw::String: result->builtin = BuiltinKind::String; break;
      default: break;
    }
    ++pos_;
    result->span.end = prevRange().end;
    return result;
  }

  if (atKw(Kw::Array)) {
    ++pos_;
    if (paramContext && !atPunct(Punct::LBracket)) {
      result->kind = ParsedType::ArrayParamT;
      result->span.end = prevRange().end;
      return result;
    }
    expectPunct(Punct::LBracket, "after 'array'");
    auto elem = parseTypeElement(false);
    if (eatPunct(Punct::Pipe)) {
      // Full array type: array[T | d1, d2, ...]
      result->kind = ParsedType::ArrayT;
      result->elem = std::move(elem);
      for (;;) {
        result->dims.push_back(parseExpression(/*allowMultiAssign=*/false));
        if (!eatPunct(Punct::Comma)) break;
      }
      expectPunct(Punct::RBracket, "to close array type");
    } else if (atPunct(Punct::RBracket)) {
      // Erased-shape parameter type: array[T] (§9.1 [5], S-35).
      if (!paramContext) {
        errorAtCur("the erased array shape 'array[T]' is only valid as a reference "
                   "parameter type (§9.1 [5])");
      }
      result->kind = ParsedType::ArrayParamT;
      result->elem = std::move(elem);
      ++pos_;
    } else {
      errorAtCur("array types are written 'array[T | dims]'; the erased shape "
                 "'array[T]' is only valid as a reference parameter type (§9.1 [5])");
      int depth = 1;
      while (depth > 0 && !at(TokKind::EndOfFile)) {
        if (atPunct(Punct::LBracket)) ++depth;
        if (atPunct(Punct::RBracket)) --depth;
        ++pos_;
      }
    }
    result->span.end = prevRange().end;
    return result;
  }

  if (at(TokKind::Identifier)) {
    result->kind = ParsedType::NamedT;
    result->nameParts.push_back(cur().text);
    ++pos_;
    while (eatPunct(Punct::ScopeRes)) {
      Token id;
      if (!expectIdentifier("after '::' in type name", id)) break;
      result->nameParts.push_back(id.text);
    }
    result->span.end = prevRange().end;
    return result;
  }

  errorAtCur("expected a type");
  result->kind = ParsedType::BuiltinT;
  result->builtin = BuiltinKind::Void;
  return result;
}

// ---------------------------------------------------------------------------
// Statements.
// ---------------------------------------------------------------------------

Stmt* Parser::parseStatement() {
  if (eatKw(Kw::Let)) return parseLet();
  if (atKw(Kw::Const)) return parseLocalConst();
  if (atKw(Kw::Type)) return parseLocalTypeAlias();
  if (atKw(Kw::Return)) return parseReturn();
  if (atKw(Kw::Break)) return parseJump(StmtKind::Break);
  if (atKw(Kw::Continue)) return parseJump(StmtKind::Continue);
  if (atKw(Kw::Yield)) return parseYield();
  if (atKw(Kw::While)) return parseWhile();
  if (atKw(Kw::For)) return parseFor();
  if (atKw(Kw::Import)) {
    errorAtCur("'import' is only allowed at the front of a module (§11.3 [2])");
    ++pos_;
    syncTo({Punct::Semi});
    eatPunct(Punct::Semi);
    return nullptr;
  }
  if (atKw(Kw::Function) || atKw(Kw::Class)) {
    errorAtCur("functions and classes may only be declared at module scope "
               "(nested declarations are forbidden, S-37)");
    syncTo({Punct::RBrace, Punct::Semi});
    return nullptr;
  }

  Expr* e = parseExpression();
  ExprStmt* stmt = ctx_.make<ExprStmt>();
  stmt->kind = StmtKind::ExprStmt;
  stmt->span = e->span;
  stmt->expr = e;
  if (eatPunct(Punct::Semi)) {
    stmt->span.end = prevRange().end;
    return stmt;
  }
  // `if`/`match` may appear as statements without a trailing semicolon (§5.1).
  if (e->kind == ExprKind::If || e->kind == ExprKind::Match ||
      e->kind == ExprKind::Block) {
    return stmt;
  }
  errorAtCur("expected ';' after expression statement");
  return stmt;
}

Stmt* Parser::parseLet() {
  SourceRange start = tokSpan(toks_[pos_ - 1]);
  bool isRef = eatPunct(Punct::Amp);
  Token nameTok;
  if (!expectIdentifier("after 'let'", nameTok)) {
    syncTo({Punct::Semi});
    eatPunct(Punct::Semi);
    return nullptr;
  }
  std::unique_ptr<ParsedType> pt;
  if (eatPunct(Punct::Colon)) {
    pt = parseType(/*paramContext=*/false);
  }
  Expr* init = nullptr;
  if (eatPunct(Punct::Assign)) {
    init = parseExpression();
  }
  expectPunct(Punct::Semi, "after 'let' declaration");

  if (isRef && !init) {
    error("reference bindings require an initializer (§7.1)", tokSpan(nameTok));
  }
  if (!isRef && !pt && !init) {
    error("'let' requires a type annotation or an initializer (§6.1 [1])",
          tokSpan(nameTok));
  }

  Decl* d = ctx_.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->name = nameTok.text;
  d->span = tokSpan(nameTok);
  VarDecl* var = ctx_.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->storage = Storage::Local;
  var->binding = isRef ? BindingMode::MutableAlias : BindingMode::Value;
  var->initializer = init;

  DeclStmt* stmt = ctx_.make<DeclStmt>();
  stmt->kind = StmtKind::DeclStmt;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->decl = d;
  if (pt) out_.pendingVarTypes[var] = std::move(pt);
  return stmt;
}

Stmt* Parser::parseLocalConst() {
  SourceRange start = tokSpan(cur());
  ++pos_; // const
  Token nameTok;
  if (!expectIdentifier("after 'const'", nameTok)) {
    syncTo({Punct::Semi});
    eatPunct(Punct::Semi);
    return nullptr;
  }
  expectPunct(Punct::Colon, "after constant name");
  auto pt = parseType(false);
  expectPunct(Punct::Assign, "constants require an initializer");
  Expr* init = parseExpression();
  expectPunct(Punct::Semi, "after constant declaration");

  Decl* d = ctx_.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->name = nameTok.text;
  d->span = tokSpan(nameTok);
  VarDecl* var = ctx_.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->storage = Storage::Local;
  var->binding = BindingMode::Value;
  var->bindingReadonly = true;
  var->initializer = init;

  DeclStmt* stmt = ctx_.make<DeclStmt>();
  stmt->kind = StmtKind::DeclStmt;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->decl = d;
  out_.pendingVarTypes[var] = std::move(pt);
  return stmt;
}

Stmt* Parser::parseLocalTypeAlias() {
  SourceRange start = tokSpan(cur());
  ++pos_; // type
  Token nameTok;
  if (!expectIdentifier("after 'type'", nameTok)) {
    syncTo({Punct::Semi});
    eatPunct(Punct::Semi);
    return nullptr;
  }
  expectPunct(Punct::Assign, "in type alias");
  auto pt = parseType(false);
  expectPunct(Punct::Semi, "after type alias");

  Decl* d = ctx_.make<Decl>();
  d->kind = Decl::Kind::TypeAlias;
  d->name = nameTok.text;
  d->span = tokSpan(nameTok);
  TypeAliasDecl* alias = ctx_.make<TypeAliasDecl>();
  alias->decl = d;
  d->alias = alias;

  DeclStmt* stmt = ctx_.make<DeclStmt>();
  stmt->kind = StmtKind::DeclStmt;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->decl = d;
  out_.pendingAliasTypes[alias] = std::move(pt);
  return stmt;
}

Stmt* Parser::parseWhile() {
  SourceRange start = tokSpan(cur());
  ++pos_; // while
  Expr* cond = parseExpression();
  Block* body = parseBlock();
  WhileStmt* stmt = ctx_.make<WhileStmt>();
  stmt->kind = StmtKind::While;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->condition = cond;
  stmt->body = body;
  return stmt;
}

Stmt* Parser::parseFor() {
  SourceRange start = tokSpan(cur());
  ++pos_; // for
  Token nameTok;
  if (!expectIdentifier("after 'for'", nameTok)) {
    syncTo({Punct::RBrace});
    return nullptr;
  }
  expectKw(Kw::In, "in for loop ('for x in expr')");
  Expr* iterable = parseExpression();
  Block* body = parseBlock();

  Decl* d = ctx_.make<Decl>();
  d->kind = Decl::Kind::Var;
  d->name = nameTok.text;
  d->span = tokSpan(nameTok);
  VarDecl* var = ctx_.make<VarDecl>();
  var->decl = d;
  d->var = var;
  var->storage = Storage::Local;
  var->binding = BindingMode::Value;
  var->bindingReadonly = true; // loop variables are read-only copies (§7.3)

  ForEachStmt* stmt = ctx_.make<ForEachStmt>();
  stmt->kind = StmtKind::ForEach;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->variable = var;
  stmt->iterable = iterable;
  stmt->body = body;
  return stmt;
}

Stmt* Parser::parseReturn() {
  SourceRange start = tokSpan(cur());
  ++pos_; // return
  Expr* value = nullptr;
  if (!atPunct(Punct::Semi)) {
    value = parseExpression();
  }
  expectPunct(Punct::Semi, "after return statement");
  ReturnStmt* stmt = ctx_.make<ReturnStmt>();
  stmt->kind = StmtKind::Return;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->value = value;
  return stmt;
}

Stmt* Parser::parseJump(StmtKind kind) {
  SourceRange start = tokSpan(cur());
  ++pos_; // break / continue
  expectPunct(Punct::Semi, "after jump statement");
  Stmt* stmt;
  if (kind == StmtKind::Break) {
    stmt = ctx_.make<BreakStmt>();
  } else {
    stmt = ctx_.make<ContinueStmt>();
  }
  stmt->kind = kind;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  return stmt;
}

Stmt* Parser::parseYield() {
  SourceRange start = tokSpan(cur());
  ++pos_; // yield
  Expr* value = parseExpression();
  expectPunct(Punct::Semi, "after yield statement");
  YieldStmt* stmt = ctx_.make<YieldStmt>();
  stmt->kind = StmtKind::Yield;
  stmt->span = start;
  stmt->span.end = prevRange().end;
  stmt->value = value;
  return stmt;
}

Block* Parser::parseBlock() {
  Block* block = ctx_.make<Block>();
  block->kind = ExprKind::Block;
  block->span = tokSpan(cur());
  expectPunct(Punct::LBrace, "to start a block");

  while (!atPunct(Punct::RBrace) && !at(TokKind::EndOfFile)) {
    if (eatPunct(Punct::Semi)) continue;

    bool isSimpleStmt = atKw(Kw::Let) || atKw(Kw::Const) || atKw(Kw::Type) ||
                        atKw(Kw::Return) || atKw(Kw::Break) || atKw(Kw::Continue) ||
                        atKw(Kw::Yield) || atKw(Kw::While) || atKw(Kw::For) ||
                        atKw(Kw::Import) || atKw(Kw::Function) || atKw(Kw::Class);
    if (isSimpleStmt) {
      if (Stmt* s = parseStatement()) {
        block->statements.push_back(s);
      }
      continue;
    }

    Expr* e = parseExpression();
    if (eatPunct(Punct::Semi)) {
      ExprStmt* stmt = ctx_.make<ExprStmt>();
      stmt->kind = StmtKind::ExprStmt;
      stmt->span = e->span;
      stmt->expr = e;
      block->statements.push_back(stmt);
      continue;
    }
    if (atPunct(Punct::RBrace) || at(TokKind::EndOfFile)) {
      // Last item: if/match without else cannot provide a block value, so it
      // stays a statement; everything else is the tail expression (§4.5).
      bool valueless = (e->kind == ExprKind::If && static_cast<If*>(e)->elseBranch == nullptr) ||
                       (e->kind == ExprKind::Match && static_cast<Match*>(e)->elseBlock == nullptr);
      if (valueless) {
        ExprStmt* stmt = ctx_.make<ExprStmt>();
        stmt->kind = StmtKind::ExprStmt;
        stmt->span = e->span;
        stmt->expr = e;
        block->statements.push_back(stmt);
        continue;
      }
      block->tail = e;
      break;
    }
    if (e->kind == ExprKind::If || e->kind == ExprKind::Match ||
        e->kind == ExprKind::Block) {
      // Branching construct followed by more items: statement, no ';'.
      ExprStmt* stmt = ctx_.make<ExprStmt>();
      stmt->kind = StmtKind::ExprStmt;
      stmt->span = e->span;
      stmt->expr = e;
      block->statements.push_back(stmt);
      continue;
    }
    errorAtCur("expected ';' or '}' after expression");
    syncTo({Punct::Semi, Punct::RBrace});
  }
  expectPunct(Punct::RBrace, "to close block");
  block->span.end = prevRange().end;
  return block;
}

// ---------------------------------------------------------------------------
// Expressions.
// ---------------------------------------------------------------------------

Expr* Parser::parseExpression(bool allowMultiAssign) {
  Expr* first = parseConditional();
  if (atPunct(Punct::Assign)) {
    if (!isLhsShape(first)) {
      error("left-hand side of '=' must be an identifier, field or element (§2.4 [2])",
            first->span);
    }
    ++pos_;
    Expr* rhs = parseExpression();
    Assign* a = ctx_.make<Assign>();
    a->kind = ExprKind::Assign;
    a->span = first->span;
    a->span.end = prevRange().end;
    a->target = first;
    a->value = rhs;
    return a;
  }
  if (allowMultiAssign && atPunct(Punct::Comma)) {
    // Multiple assignment: lhs {"," lhs} "=" expr {"," expr} (§4.7).
    std::vector<Expr*> targets{first};
    while (eatPunct(Punct::Comma)) {
      Expr* t = parseConditional();
      if (!isLhsShape(t)) {
        error("left-hand side of multiple assignment must be an identifier, field "
              "or element (§4.7)",
              t->span);
      }
      targets.push_back(t);
    }
    expectPunct(Punct::Assign, "in multiple assignment");
    std::vector<Expr*> values;
    values.push_back(parseConditional());
    while (eatPunct(Punct::Comma)) {
      values.push_back(parseConditional());
    }
    if (targets.size() != values.size()) {
      error("multiple assignment requires equal numbers of targets and values (§4.7 [1])",
            first->span);
    }
    MultiAssign* m = ctx_.make<MultiAssign>();
    m->kind = ExprKind::MultiAssign;
    m->span = first->span;
    m->span.end = prevRange().end;
    m->targets = std::move(targets);
    m->values = std::move(values);
    return m;
  }
  return first;
}

bool Parser::isLhsShape(Expr* e) const {
  return e->kind == ExprKind::Name || e->kind == ExprKind::Field ||
         e->kind == ExprKind::Index;
}

Expr* Parser::parseConditional() { return parseOr(); }

Expr* Parser::parseOr() {
  Expr* lhs = parseXor();
  while (atKw(Kw::Or)) {
    ++pos_;
    Expr* rhs = parseXor();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = BinaryOpK::Or;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseXor() {
  Expr* lhs = parseAnd();
  while (atKw(Kw::Xor)) {
    ++pos_;
    Expr* rhs = parseAnd();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = BinaryOpK::Xor;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseAnd() {
  Expr* lhs = parseEquality();
  while (atKw(Kw::And)) {
    ++pos_;
    Expr* rhs = parseEquality();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = BinaryOpK::And;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseEquality() {
  Expr* lhs = parseRelational();
  while (atPunct(Punct::EqualEqual) || atPunct(Punct::NotEqual)) {
    BinaryOpK op = atPunct(Punct::EqualEqual) ? BinaryOpK::Equal : BinaryOpK::NotEqual;
    ++pos_;
    Expr* rhs = parseRelational();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = op;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseRelational() {
  Expr* lhs = parseAdditive();
  while (atPunct(Punct::Less) || atPunct(Punct::Greater) ||
         atPunct(Punct::LessEqual) || atPunct(Punct::GreaterEqual)) {
    BinaryOpK op;
    if (atPunct(Punct::Less)) op = BinaryOpK::Less;
    else if (atPunct(Punct::Greater)) op = BinaryOpK::Greater;
    else if (atPunct(Punct::LessEqual)) op = BinaryOpK::LessEqual;
    else op = BinaryOpK::GreaterEqual;
    ++pos_;
    Expr* rhs = parseAdditive();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = op;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseAdditive() {
  Expr* lhs = parseMultiplicative();
  while (atPunct(Punct::Plus) || atPunct(Punct::Minus)) {
    BinaryOpK op = atPunct(Punct::Plus) ? BinaryOpK::Add : BinaryOpK::Subtract;
    ++pos_;
    Expr* rhs = parseMultiplicative();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = op;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseMultiplicative() {
  Expr* lhs = parseUnary();
  while (atPunct(Punct::Star) || atPunct(Punct::Slash) || atPunct(Punct::Percent)) {
    BinaryOpK op = atPunct(Punct::Star)       ? BinaryOpK::Multiply
                   : atPunct(Punct::Slash)    ? BinaryOpK::Divide
                                              : BinaryOpK::Remainder;
    ++pos_;
    Expr* rhs = parseUnary();
    Binary* b = ctx_.make<Binary>();
    b->kind = ExprKind::Binary;
    b->op = op;
    b->lhs = lhs;
    b->rhs = rhs;
    b->span = lhs->span;
    b->span.end = prevRange().end;
    lhs = b;
  }
  return lhs;
}

Expr* Parser::parseUnary() {
  if (atKw(Kw::Not) || atPunct(Punct::Minus) || atPunct(Punct::Plus)) {
    UnaryOpK op = atKw(Kw::Not)             ? UnaryOpK::Not
                  : atPunct(Punct::Minus)   ? UnaryOpK::Negate
                                            : UnaryOpK::Plus;
    SourceRange start = tokSpan(cur());
    ++pos_;
    Expr* operand = parseUnary();
    Unary* u = ctx_.make<Unary>();
    u->kind = ExprKind::Unary;
    u->op = op;
    u->span = start;
    u->span.end = prevRange().end;
    u->operand = operand;
    return u;
  }
  return parsePostfix();
}

Expr* Parser::parsePostfix() {
  Expr* e = parsePrimary();
  for (;;) {
    if (atPunct(Punct::LParen)) {
      ++pos_;
      CallSite* call = ctx_.make<CallSite>();
      call->kind = ExprKind::CallSite;
      call->callee = e;
      call->span = e->span;
      if (!atPunct(Punct::RParen)) {
        for (;;) {
          call->args.push_back(parseExpression(/*allowMultiAssign=*/false));
          if (!eatPunct(Punct::Comma)) break;
        }
      }
      expectPunct(Punct::RParen, "to close argument list");
      call->span.end = prevRange().end;
      e = call;
      continue;
    }
    if (atPunct(Punct::LBracket)) {
      ++pos_;
      Expr* first = parseExpression(/*allowMultiAssign=*/false);
      if (eatPunct(Punct::Colon)) {
        // Slice suffix: s[begin:end] (§4.10 [2]).
        Expr* second = parseExpression(/*allowMultiAssign=*/false);
        expectPunct(Punct::RBracket, "to close slice");
        StringSlice* s = ctx_.make<StringSlice>();
        s->kind = ExprKind::StringSlice;
        s->object = e;
        s->begin = first;
        s->end = second;
        s->span = e->span;
        s->span.end = prevRange().end;
        e = s;
        continue;
      }
      Index* idx = ctx_.make<Index>();
      idx->kind = ExprKind::Index;
      idx->object = e;
      idx->span = e->span;
      idx->indices.push_back(first);
      while (eatPunct(Punct::Comma)) {
        idx->indices.push_back(parseExpression(/*allowMultiAssign=*/false));
      }
      expectPunct(Punct::RBracket, "to close index");
      idx->span.end = prevRange().end;
      e = idx;
      continue;
    }
    if (atPunct(Punct::Dot)) {
      ++pos_;
      Token nameTok;
      if (!expectIdentifier("after '.'", nameTok)) {
        break;
      }
      Field* f = ctx_.make<Field>();
      f->kind = ExprKind::Field;
      f->object = e;
      f->member = nameTok.text;
      f->span = e->span;
      f->span.end = nameTok.end;
      e = f;
      continue;
    }
    break;
  }
  return e;
}

Expr* Parser::parsePrimary() {
  const Token& t = cur();
  SourceRange r = tokSpan(t);

  switch (t.kind) {
    case TokKind::IntLiteral: {
      ++pos_;
      IntLit* e = ctx_.make<IntLit>();
      e->kind = ExprKind::IntLit;
      e->raw = t.intValue;
      e->span = r;
      return e;
    }
    case TokKind::FloatLiteral: {
      ++pos_;
      FloatLit* e = ctx_.make<FloatLit>();
      e->kind = ExprKind::FloatLit;
      e->value = t.floatValue;
      e->span = r;
      return e;
    }
    case TokKind::CharLiteral: {
      ++pos_;
      CharLit* e = ctx_.make<CharLit>();
      e->kind = ExprKind::CharLit;
      e->value = t.charValue;
      e->span = r;
      return e;
    }
    case TokKind::StringLiteral: {
      ++pos_;
      StringLit* e = ctx_.make<StringLit>();
      e->kind = ExprKind::StringLit;
      e->bytes = t.stringValue;
      e->span = r;
      return e;
    }
    case TokKind::Identifier: {
      ++pos_;
      Name* e = ctx_.make<Name>();
      e->kind = ExprKind::Name;
      e->parts.push_back(t.text);
      e->span = r;
      while (atPunct(Punct::ScopeRes)) {
        // Qualified names are atomic primaries (§1.7 [1], §4.2 [2]).
        ++pos_;
        if (!at(TokKind::Identifier)) {
          error("expected name after '::'", r);
          break;
        }
        e->parts.push_back(cur().text);
        e->span.end = cur().end;
        ++pos_;
      }
      return e;
    }
    default:
      break;
  }

  if (atKw(Kw::True) || atKw(Kw::False)) {
    ++pos_;
    BoolLit* e = ctx_.make<BoolLit>();
    e->kind = ExprKind::BoolLit;
    e->value = t.keyword == Kw::True;
    e->span = r;
    return e;
  }
  if (atKw(Kw::None)) {
    ++pos_;
    NoneLit* e = ctx_.make<NoneLit>();
    e->kind = ExprKind::NoneLit;
    e->span = r;
    return e;
  }
  if (atKw(Kw::Self) || atKw(Kw::Super)) {
    ++pos_;
    Name* e = ctx_.make<Name>();
    e->kind = ExprKind::Name;
    e->parts.push_back(t.text);
    e->span = r;
    return e;
  }
  if ((t.keyword == Kw::Int || t.keyword == Kw::Char || t.keyword == Kw::Float) &&
      peek().kind == TokKind::Punct && peek().punct == Punct::LParen) {
    // Explicit conversion call form T(expr) (§1.6 [3], §3.6 [4]).
    ++pos_;
    Name* e = ctx_.make<Name>();
    e->kind = ExprKind::Name;
    e->parts.push_back(t.text);
    e->span = r;
    return e;
  }
  if (atKw(Kw::Await)) {
    ++pos_;
    Await* e = ctx_.make<Await>();
    e->kind = ExprKind::Await;
    e->span = r;
    e->task = parseUnary(); // prefix operator, binds like unary (§12.2 [5])
    e->span.end = prevRange().end;
    return e;
  }
  if (atPunct(Punct::LParen)) {
    ++pos_;
    Expr* e = parseExpression();
    expectPunct(Punct::RParen, "to close parenthesized expression");
    return e;
  }
  if (atPunct(Punct::LBracket)) {
    return parseArrayLiteral();
  }
  if (atPunct(Punct::LBrace)) {
    return parseBlock();
  }
  if (atKw(Kw::If)) {
    return parseIf();
  }
  if (atKw(Kw::Match)) {
    return parseMatch();
  }

  errorAtCur("expected an expression");
  NoneLit* e = ctx_.make<NoneLit>(); // recovery placeholder
  e->kind = ExprKind::NoneLit;
  e->span = r;
  e->synthesized = true;
  if (!atPunct(Punct::RBrace) && !atPunct(Punct::Semi) && !at(TokKind::EndOfFile)) ++pos_;
  return e;
}

Expr* Parser::parseArrayLiteral() {
  SourceRange start = tokSpan(cur());
  expectPunct(Punct::LBracket, "to start array literal");
  ArrayLit* lit = ctx_.make<ArrayLit>();
  lit->kind = ExprKind::ArrayLit;
  lit->span = start;
  if (!atPunct(Punct::RBracket)) {
    for (;;) {
      lit->nested.push_back(parseExpression(/*allowMultiAssign=*/false));
      if (!eatPunct(Punct::Comma)) break;
      if (atPunct(Punct::RBracket)) break; // single trailing comma allowed (§1.5)
    }
  }
  expectPunct(Punct::RBracket, "to close array literal");
  lit->span.end = prevRange().end;
  return lit;
}

Expr* Parser::parseIf() {
  SourceRange start = tokSpan(cur());
  ++pos_; // if
  Expr* cond = parseExpression();
  Block* thenBlock = parseBlock();

  If* top = ctx_.make<If>();
  top->kind = ExprKind::If;
  top->span = start;
  top->condition = cond;
  top->thenBlock = thenBlock;
  If* current = top;

  // elseif chain: normalize to right-nested If nodes (契约 §11.2).
  while (atKw(Kw::Elseif)) {
    SourceRange elseifSpan = tokSpan(cur());
    ++pos_;
    Expr* cond2 = parseExpression();
    Block* then2 = parseBlock();
    elseifSpan.end = prevRange().end;
    If* nested = ctx_.make<If>();
    nested->kind = ExprKind::If;
    nested->span = elseifSpan;
    nested->condition = cond2;
    nested->thenBlock = then2;
    current->elseBranch = nested;
    current = nested;
  }
  if (atKw(Kw::Else)) {
    ++pos_;
    Block* elseBlock = parseBlock();
    current->elseBranch = elseBlock;
  }

  top->span.end = prevRange().end;
  return top;
}

Expr* Parser::parseMatch() {
  SourceRange start = tokSpan(cur());
  ++pos_; // match
  Expr* subject = parseExpression();
  expectPunct(Punct::LBrace, "after match subject");
  Match* m = ctx_.make<Match>();
  m->kind = ExprKind::Match;
  m->span = start;
  m->subject = subject;

  while (!atPunct(Punct::RBrace) && !at(TokKind::EndOfFile)) {
    if (atKw(Kw::Else)) {
      ++pos_;
      expectPunct(Punct::FatArrow, "after 'else' in match");
      m->elseBlock = parseBlock();
      continue;
    }
    MatchArm arm;
    arm.span = tokSpan(cur());
    arm.pattern = parseExpression();
    if (!expectPunct(Punct::FatArrow, "after match pattern")) {
      syncTo({Punct::RBrace});
      break;
    }
    arm.body = parseBlock();
    arm.span.end = prevRange().end;
    m->arms.push_back(std::move(arm));
  }
  expectPunct(Punct::RBrace, "to close match");
  m->span.end = prevRange().end;
  return m;
}

} // namespace nova
