// Frontend AST and semantic annotations.
//
// The frontend parses into this mutable AST (arena-allocated), the semantic
// analyzer annotates and rewrites it, and the contract emitter translates it
// 1:1 into nova::ast::v1 nodes (契约 §2.3 explicitly allows a different
// internal representation). Node kinds mirror the contract payload set so the
// emitter is a straight walk; the few parser-only nodes (Name, CallSite,
// unresolved Field/Index) are replaced by Sema.
//
// Conventions:
//  * All nodes are allocated from AstContext and live for the whole compilation.
//  * `synthesized` marks nodes not written by the user (defaults, range
//    arguments, initializer_self, ...). The emitter maps it to SourceOrigin.
//  * Sema fills `Expr::info` (type, category, access, completion, borrow).
#pragma once

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "nova/Ast/Types.h"
#include "nova/Support/SourceManager.h"

namespace nova {

// ---------------------------------------------------------------------------
// Enumerations shared with the contract.
// ---------------------------------------------------------------------------

enum class Visibility : std::uint8_t { Public, Protected, Private };
enum class Storage : std::uint8_t { Parameter, Local, InstanceField, StaticField, GlobalConstant };
enum class ParameterRole : std::uint8_t { User, Self };
enum class ExecutionKind : std::uint8_t { Sync, Async, Generator };
enum class Linkage : std::uint8_t { Internal, Exported, ImportedNova, ImportedNative };
enum class BuiltinOp : std::uint8_t {
  None, Input, Print, Println, Format, ArrayLength, StringLength, ProcessExit
};
enum class DispatchKind : std::uint8_t { Direct, Virtual, Super, Builtin };
enum class ParameterEffectKind : std::uint8_t {
  None, Read, Write, ReadWrite,
  InitializeOnNormalReturn, InitializeOnTrueReturn
};
enum class Category : std::uint8_t { Value, Place, Borrow, Void };
enum class Completion : std::uint8_t { MayComplete, NoNormalCompletion };
enum class BorrowOrigin : std::uint8_t {
  LocalSlot, ParameterSlot, ParameterBorrow, StaticStorage, HeapInterior, View
};
enum class LifetimeCheck : std::uint8_t { ProvenStatic, RequiresRuntimeValidation };
enum class IterableKind : std::uint8_t { Array, String, StringSlice, Stream };
enum class UnaryOpK : std::uint8_t { Plus, Negate, Not };
enum class BinaryOpK : std::uint8_t {
  Add, Subtract, Multiply, Divide, Remainder,
  Less, Greater, LessEqual, GreaterEqual, Equal, NotEqual, And, Or, Xor
};
enum class ConversionKind : std::uint8_t { CharToInt, IntToFloat, FloatToInt, IntToChar, DerivedToBase };
enum class ConversionOrigin : std::uint8_t { Explicit, Implicit };

struct Access {
  bool mayRead = true;
  bool mayWritePlace = false;
  bool mayMutateObject = false;
};

// ---------------------------------------------------------------------------
// Arena.
// ---------------------------------------------------------------------------

class AstContext {
public:
  AstContext() = default;
  AstContext(const AstContext&) = delete;
  AstContext& operator=(const AstContext&) = delete;

  template <class T, class... Args>
  T* make(Args&&... args) {
    auto owned = std::make_unique<T>(std::forward<Args>(args)...);
    T* raw = owned.get();
    nodes_.emplace_back(owned.release(), [](void* p) { delete static_cast<T*>(p); });
    return raw;
  }

private:
  std::vector<std::unique_ptr<void, void (*)(void*)>> nodes_;
};

// ---------------------------------------------------------------------------
// Scopes and declarations.
// ---------------------------------------------------------------------------

enum class ScopeKind : std::uint8_t { Package, Module, Function, Block, Iteration, FullExpression };

struct Scope {
  ScopeKind kind;
  Scope* parent = nullptr;
  struct ModuleInfo* module = nullptr;
  // Direct bindings; function names may hold several overloads.
  std::vector<struct Decl*> decls;
  bool declares(const std::string& name) const;

  void add(Decl* d);
  // Finds declarations with the given name declared directly in this scope.
  std::vector<Decl*> find(const std::string& name) const;
};

struct BorrowFact;

// A unified declaration record. Payloads are separate arena objects; exactly
// one payload pointer is non-null according to `kind`.
struct Decl {
  enum class Kind : std::uint8_t { Var, Func, Class, TypeAlias };
  Kind kind;
  std::string name;
  SourceRange span;
  bool synthesized = false;

  Scope* scope = nullptr;          // lexical scope of declaration
  struct ModuleInfo* module = nullptr;
  ClassDecl* ownerClass = nullptr; // non-null for class members
  Visibility visibility = Visibility::Private;

  struct VarDecl* var = nullptr;
  struct FuncDecl* func = nullptr;
  struct ClassDecl* klass = nullptr;
  struct TypeAliasDecl* alias = nullptr;

  bool isFunc() const { return kind == Kind::Func; }
};

struct VarDecl {
  Decl* decl = nullptr;
  const Type* type = nullptr;
  Storage storage = Storage::Local;
  BindingMode binding = BindingMode::Value;
  bool bindingReadonly = false;   // cannot (re)write this binding
  bool objectReadonly = false;    // objects reached via this decl are immutable
  ParameterRole paramRole = ParameterRole::User;
  struct Expr* initializer = nullptr; // null when declared without one
  // Sema: borrow fact describing this decl's storage source (aliases, params).
  BorrowFact* borrow = nullptr;
};

struct ResultSpec {
  const Type* type = nullptr;
  ResultMode mode = ResultMode::Value;
};

struct FuncDecl {
  Decl* decl = nullptr;
  std::vector<VarDecl*> params;        // user parameters, source order
  VarDecl* selfParam = nullptr;        // synthesized self for instance methods/ctors
  ResultSpec result;
  bool resultTypeExplicit = false;
  ExecutionKind execution = ExecutionKind::Sync;
  Linkage linkage = Linkage::Internal;
  BuiltinOp builtin = BuiltinOp::None;
  bool isConstructor = false;
  bool isStatic = false;
  bool overrideWritten = false; // `override` modifier present in source
  bool hasTypedVariadicTail = false;
  FuncDecl* overrides = nullptr;
  Scope* functionScope = nullptr;
  struct Block* body = nullptr;    // null for declarations/imports

  // Function semantic summary (契约 §14.3), computed by Sema.
  std::vector<ParameterEffectKind> paramEffects; // per user param index
  ParameterEffectKind receiverEffect = ParameterEffectKind::None;
  std::vector<std::uint32_t> returnedBorrowParams;
  bool mayReturnSelfBorrow = false;
  bool mayReturnStaticBorrow = false;
  bool mayReturnHeapBorrow = false;

  // Flow-analysis results (alias parameters written/read through in the body).
  std::set<const VarDecl*> flowWrittenThrough;
  std::set<const VarDecl*> flowReadThrough;

  bool isAsync() const { return execution == ExecutionKind::Async; }
  bool isGenerator() const { return execution == ExecutionKind::Generator; }
};

struct BaseClassInfo {
  ClassDecl* decl = nullptr;
  Visibility access = Visibility::Public;
};

struct ClassDecl {
  Decl* decl = nullptr;
  std::vector<Decl*> members;          // source order across access groups
  BaseClassInfo base;                  // base.decl == nullptr for none
  VarDecl* initializerSelf = nullptr;  // shared instance-field initializer context
  FuncDecl* synthesizedCtor = nullptr; // implicit no-arg constructor, if generated
};

struct TypeAliasDecl {
  Decl* decl = nullptr;
  const Type* canonicalType = nullptr;
};

// ---------------------------------------------------------------------------
// Expressions.
// ---------------------------------------------------------------------------

struct BorrowFact {
  BorrowOrigin origin = BorrowOrigin::LocalSlot;
  VarDecl* rootDecl = nullptr;      // root storage declaration (nullable)
  struct Expr* ownerValue = nullptr; // evaluated owner for heap interiors/views
  Scope* useRegion = nullptr;
  std::vector<BorrowFact*> dependencies;
  LifetimeCheck check = LifetimeCheck::ProvenStatic;
};

struct ExprInfo {
  const Type* type = nullptr;
  Category category = Category::Void;
  Access access;
  Completion completion = Completion::MayComplete;
  BorrowFact* borrow = nullptr; // required for Borrow, optional for Place
};

enum class ExprKind : std::uint8_t {
  BoolLit, CharLit, IntLit, FloatLit, StringLit, NoneLit, ArrayLit,
  Name,          // parser-only: bare or qualified name, resolved by Sema
  DeclRef, Read, Unary, Binary, Convert,
  MaterializeTemp, BindRef, Assign, MultiAssign,
  CallSite,      // parser-only: unresolved call
  Call, Construct, Field, Index, StringSlice,
  Block, If, Match, Await,
};

struct Expr {
  ExprKind kind = ExprKind::BoolLit; // overwritten at construction sites
  SourceRange span;
  bool synthesized = false;
  ExprInfo info;
  virtual ~Expr() = default;
  Expr() = default;
 protected:
  explicit Expr(ExprKind k) : kind(k) {}
};

struct BoolLit : Expr { bool value = false; };
struct CharLit : Expr { std::uint8_t value = 0; };
struct IntLit : Expr {
  std::uint64_t raw = 0;   // lexer magnitude; range-checked by Sema
  std::int32_t value = 0;  // checked value (filled by Sema)
  bool negatedOperand = false; // operand of a unary minus written as -N
};
struct FloatLit : Expr {
  double value = 0.0;
  std::uint64_t bits = 0;  // binary64 bit pattern (filled by Sema)
};
struct StringLit : Expr { std::string bytes; };
struct NoneLit : Expr {};
struct ArrayLit : Expr {
  // Parser keeps the nested written shape; Sema validates rectangularity and
  // flattens row-major into `elements` for the contract.
  std::vector<Expr*> nested; // per-dimension structure (leaf = element expr)
  std::vector<Expr*> elements; // flat row-major (after Sema)
  std::uint32_t writtenDepth = 1; // nesting depth of the written literal
};

struct Name : Expr {
  std::vector<std::string> parts; // 1 = bare name, more = a::b::c
};

struct DeclRef : Expr { VarDecl* var = nullptr; };
struct Read : Expr { Expr* place = nullptr; };
struct Unary : Expr { UnaryOpK op; Expr* operand = nullptr; };
struct Binary : Expr { BinaryOpK op; Expr* lhs = nullptr; Expr* rhs = nullptr; };
struct Convert : Expr {
  ConversionKind convKind;
  ConversionOrigin origin = ConversionOrigin::Implicit;
  Expr* operand = nullptr;
};
struct MaterializeTemp : Expr { Expr* value = nullptr; Scope* lifetimeScope = nullptr; };
struct BindRef : Expr { Expr* place = nullptr; BindingMode mode = BindingMode::Value; };
struct Assign : Expr { Expr* target = nullptr; Expr* value = nullptr; };
struct MultiAssign : Expr { std::vector<Expr*> targets; std::vector<Expr*> values; };

// Parser-level call: callee is a Name or postfix chain; Sema replaces this
// node with Call (function/method/builtin/super) or Construct (class name).
struct CallSite : Expr {
  Expr* callee = nullptr;
  std::vector<Expr*> args;
};

struct CallArg {
  Expr* expression = nullptr;
  BindingMode binding = BindingMode::Value;
  ParameterEffectKind effect = ParameterEffectKind::Read;
};

struct Call : Expr {
  FuncDecl* callee = nullptr;
  DispatchKind dispatch = DispatchKind::Direct;
  Scope* callScope = nullptr;
  Expr* receiver = nullptr; // instance methods; null otherwise
  ParameterEffectKind receiverEffect = ParameterEffectKind::None;
  std::vector<CallArg> args;     // user arguments only (no self)
  Scope* taskOwner = nullptr;    // async task creation only
  bool hasVariadicTail = false;  // print/println/format/input typed tails
};

struct Construct : Expr {
  ClassDecl* klass = nullptr;
  FuncDecl* ctor = nullptr;
  Scope* callScope = nullptr;
  std::vector<CallArg> args;
};

// Parser-level member access; Sema resolves `member` to a declaration and
// rewrites class-name heads into static references where appropriate.
struct Field : Expr {
  Expr* object = nullptr;
  std::string member;
  Decl* decl = nullptr;       // resolved member (field/method/static)
  bool viaSuper = false;      // super.member access
  bool isStaticAccess = false; // Class::member or module-qualified static
};

struct Index : Expr { Expr* object = nullptr; std::vector<Expr*> indices; };
struct StringSlice : Expr { Expr* object = nullptr; Expr* begin = nullptr; Expr* end = nullptr; };

struct Block : Expr {
  Scope* scope = nullptr;
  std::vector<struct Stmt*> statements;
  Expr* tail = nullptr; // optional trailing expression providing the block value
};

struct If : Expr {
  Expr* condition = nullptr;
  Block* thenBlock = nullptr;
  Expr* elseBranch = nullptr; // Block or nested If (elseif), optional
};

struct MatchArm {
  SourceRange span;
  Expr* pattern = nullptr; // classified by Sema into value/predicate pattern
  bool isPredicate = false;
  Block* body = nullptr;
};

struct Match : Expr {
  Expr* subject = nullptr;
  std::vector<MatchArm> arms;
  Block* elseBlock = nullptr; // optional in statement context
};

struct Await : Expr { Expr* task = nullptr; };

// ---------------------------------------------------------------------------
// Statements.
// ---------------------------------------------------------------------------

enum class StmtKind : std::uint8_t {
  ExprStmt, DeclStmt, While, ForRange, ForEach, Return, Break, Continue, Yield,
};

struct Stmt {
  StmtKind kind = StmtKind::ExprStmt; // overwritten at construction sites
  SourceRange span;
  bool synthesized = false;
  virtual ~Stmt() = default;
  Stmt() = default;
 protected:
  explicit Stmt(StmtKind k) : kind(k) {}
};

struct ExprStmt : Stmt { Expr* expr = nullptr; };
struct DeclStmt : Stmt { Decl* decl = nullptr; }; // local var or local type alias
struct WhileStmt : Stmt { Expr* condition = nullptr; Block* body = nullptr; };
struct ForRangeStmt : Stmt {
  VarDecl* variable = nullptr;
  Scope* iterationScope = nullptr;
  Expr* start = nullptr;
  Expr* stop = nullptr;
  Expr* step = nullptr;
  Block* body = nullptr;
};
struct ForEachStmt : Stmt {
  VarDecl* variable = nullptr;
  Scope* iterationScope = nullptr;
  IterableKind iterKind = IterableKind::Array;
  Expr* iterable = nullptr;
  Block* body = nullptr;
};
struct ReturnStmt : Stmt { FuncDecl* function = nullptr; Expr* value = nullptr; };
struct BreakStmt : Stmt { Stmt* loop = nullptr; };
struct ContinueStmt : Stmt { Stmt* loop = nullptr; };
struct YieldStmt : Stmt { FuncDecl* function = nullptr; Expr* value = nullptr; };

// ---------------------------------------------------------------------------
// Modules.
// ---------------------------------------------------------------------------

struct ModuleInfo {
  std::string packageName;
  std::string moduleName;
  Scope* scope = nullptr;
  std::vector<Decl*> decls;              // top-level declarations, source order
  std::vector<ModuleInfo*> imports;      // resolved import targets
  std::vector<SourceRange> importSpans;
  bool synthesized = false;              // built-in interface modules (uni, math)
  FileIndex file = 0;                    // source buffer index
};

// ---------------------------------------------------------------------------
// Parsed (unresolved) type expressions.
//
// Types may name classes and type aliases that only Sema can resolve, so the
// parser produces this lightweight tree and Sema lowers it to const Type*.
// It is transient and not part of the contract output.
// ---------------------------------------------------------------------------
struct ParsedType {
  enum Kind : std::uint8_t { BuiltinT, NamedT, ArrayT, ArrayParamT, RefT };
  Kind kind = BuiltinT;
  BuiltinKind builtin = BuiltinKind::Void;
  std::vector<std::string> nameParts;    // NamedT
  std::unique_ptr<ParsedType> elem;      // ArrayT / RefT / ArrayParamT element
  std::vector<Expr*> dims;               // ArrayT dimension expressions
  bool constPrefix = false;              // "const &T" / bare "const T"
  bool constSuffix = false;              // "&T const"
  SourceRange span;
};

// Parser output handed to Sema: the AST plus pending type resolutions.
struct ParseOutput {
  ModuleInfo* module = nullptr;
  std::unordered_map<const void*, std::unique_ptr<ParsedType>> pendingVarTypes;    // VarDecl*
  std::unordered_map<const void*, std::unique_ptr<ParsedType>> pendingFuncResults; // FuncDecl* (absent = omitted)
  std::unordered_map<const void*, std::unique_ptr<ParsedType>> pendingAliasTypes;  // TypeAliasDecl*
  std::unordered_map<const void*, std::vector<std::string>> pendingBaseNames;      // ClassDecl*
  std::vector<std::pair<std::vector<std::string>, SourceRange>> importDecls;       // name parts + span
  std::vector<std::pair<std::vector<std::string>, FuncDecl*>> methodDefinitions;   // out-of-class bodies
};

} // namespace nova
