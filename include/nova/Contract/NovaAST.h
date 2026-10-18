// Nova 前端—中端 AST 交接契约数据结构（契约 v1.0）
//
// 本文件是《Nova-AST交接契约-单文件版.md》第 19 节（完整 C++17 数据结构）
// 的独立提取版，逐字保留其结构定义，仅添加本说明与 include 保护。
//
// 来源与约束：
//   * 契约版本 contract_version = {1, 0}，语义基线 = Nova 语言规范合并版 2.0（2026-10-15 终版）。
//   * 结构可构造不代表字段组合合法；生产方（前端）必须按契约正文显式填完字段，
//     消费方（中端）必须按契约 §16.2 做入口校验。
//   * 禁止修改本文件中的节点、字段与枚举：它是前中端双方共同引用的接口。
//     扩展须经双方协商并升级契约版本。
//
// 中端概念入口（见契约 §19.1）：
//   lower(const TranslationUnit&, const LoweringOptions&)
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace nova::ast::v1 {

template <class Tag> struct Id { std::uint32_t value; };
using NodeId = Id<struct NodeTag>;
using ExprId = Id<struct ExprTag>;
using StmtId = Id<struct StmtTag>;
using DeclId = Id<struct DeclTag>;
using TypeId = Id<struct TypeTag>;
using ScopeId = Id<struct ScopeTag>;
using ModuleId = Id<struct ModuleTag>;
using FileId = Id<struct FileTag>;
using BorrowId = Id<struct BorrowTag>;

struct SourceSpan { FileId file; std::uint32_t begin, end; };
enum class SourceOrigin { Written, Synthesized };
struct NodeHeader {
  NodeId id;
  SourceSpan span;
  SourceOrigin origin;
};
struct SourceFile { std::string display_path, utf8_content; };
enum class ScopeKind { Package, Module, Function, Block, Iteration, FullExpression };
struct Scope {
  ScopeKind kind;
  std::optional<ScopeId> parent;
  ModuleId module;
};

// Semantic object types, independent of machine layout and LLVM IR types.
enum class BuiltinKind { Void, Bool, Char, Int, Float, String };
struct BuiltinType { BuiltinKind kind; };
struct ClassType { DeclId declaration; };
struct FixedArrayType { TypeId element; std::vector<std::uint64_t> dimensions; };
struct ArrayParameterType {
  std::optional<TypeId> element; // Present: array[T]; absent: erased array parameter.
};
struct TaskType { DeclId function; TypeId result; };
struct StreamType { DeclId function; TypeId element; };
using Type = std::variant<BuiltinType, ClassType, FixedArrayType,
  ArrayParameterType, TaskType, StreamType>;

enum class BindingMode { Value, MutableAlias, ReadOnlyAlias, CallReadOnlyAlias };
enum class ResultMode { Value, MutableBorrow, ReadOnlyBorrow };
struct ResultSpec { TypeId type; ResultMode mode; };
enum class Visibility { Public, Protected, Private };
enum class Storage { Parameter, Local, InstanceField, StaticField, GlobalConstant };
enum class ParameterRole { User, Self };
enum class ExecutionKind { Sync, Async, Generator };
enum class Linkage { Internal, Exported, ImportedNova, ImportedNative };
enum class BuiltinOperation {
  None, Input, Print, Println, Format, ArrayLength, StringLength, ProcessExit
};

struct VariableDecl {
  TypeId type;
  Storage storage;
  BindingMode binding;
  bool binding_readonly;
  bool object_readonly;
  ParameterRole parameter_role;
  std::optional<ExprId> initializer;
};
struct FunctionDecl {
  std::vector<DeclId> parameters;  // User parameters, source order.
  std::optional<DeclId> self_parameter;
  ResultSpec result;              // Generator element type; async result type.
  bool result_type_explicit;      // Required for generators; false for constructors.
  ExecutionKind execution;
  Linkage linkage;
  BuiltinOperation builtin;
  bool is_constructor;
  bool is_static;
  bool has_typed_variadic_tail;   // Reserved for approved builtins only.
  std::optional<DeclId> overrides;
  ScopeId function_scope;
  std::optional<ExprId> body;      // BlockExpr, absent for declarations/imports.
};
struct BaseClass { DeclId declaration; Visibility inheritance_access; };
struct ClassDecl {
  std::optional<DeclId> initializer_self; // Shared instance-field initializer context.
  std::optional<BaseClass> base;
  std::vector<DeclId> members;     // Source declaration order, across access groups.
};
struct TypeAliasDecl { TypeId canonical_type; };
using DeclPayload = std::variant<VariableDecl, FunctionDecl, ClassDecl, TypeAliasDecl>;
struct Decl {
  NodeHeader node;
  std::string name;
  ModuleId module;
  ScopeId scope;
  std::optional<DeclId> owner_class;
  Visibility visibility;
  DeclPayload payload;
};

enum class Category { Value, Place, Borrow, Void };
enum class Completion { MayComplete, NoNormalCompletion };
struct Access {
  bool may_read;
  bool may_write_place;
  bool may_mutate_object;
};
struct ExprInfo {
  TypeId type;                    // Referent object type for Place/Borrow.
  Category category;
  Access access;
  Completion completion;
  std::optional<BorrowId> borrow;
};

struct BoolLiteral { bool value; };
struct CharLiteral { std::uint8_t value; };
struct IntLiteral { std::int32_t value; };
struct FloatLiteral { std::uint64_t binary64_bits; };
struct StringLiteral { std::string utf8_bytes; };
struct NoneLiteral {};
struct ArrayLiteral { std::vector<ExprId> elements; }; // Flat row-major elements.
struct DeclRefExpr { DeclId declaration; };
struct ReadExpr { ExprId place; }; // Semantic lvalue-to-rvalue, not an IR load.
enum class UnaryOp { Plus, Negate, Not };
struct UnaryExpr { UnaryOp op; ExprId operand; };
enum class BinaryOp {
  Add, Subtract, Multiply, Divide, Remainder,
  Less, Greater, LessEqual, GreaterEqual, Equal, NotEqual, And, Or, Xor
};
struct BinaryExpr { BinaryOp op; ExprId left, right; };
enum class ConversionKind { CharToInt, IntToFloat, FloatToInt, IntToChar, DerivedToBase };
enum class ConversionOrigin { Explicit, Implicit };
struct ConvertExpr {
  ConversionKind kind;
  ConversionOrigin origin;
  ExprId operand;                 // Destination type is ExprInfo::type.
};
struct MaterializeTemporaryExpr { ExprId value; ScopeId lifetime_scope; };
struct BindReferenceExpr { ExprId place; BindingMode mode; };
struct AssignExpr { ExprId target, value; };
struct MultiAssignExpr { std::vector<ExprId> targets, values; };
enum class ParameterEffectKind {
  None, Read, Write, ReadWrite,
  InitializeOnNormalReturn, InitializeOnTrueReturn
};
struct CallArgument {
  ExprId expression;
  BindingMode binding;
  ParameterEffectKind effect;
};
enum class DispatchKind { Direct, Virtual, Super, Builtin };
struct CallExpr {
  DeclId callee;                  // Exact resolved FunctionDecl; no vtable offset.
  DispatchKind dispatch;
  ScopeId call_scope;             // Bounds call-only temporaries and borrows.
  std::optional<ExprId> receiver;
  ParameterEffectKind receiver_effect;
  std::vector<CallArgument> arguments;
  std::optional<ScopeId> task_owner;
};
struct ConstructExpr {
  DeclId class_decl, constructor;
  ScopeId call_scope;
  std::vector<CallArgument> arguments;
};
struct FieldExpr { ExprId object; DeclId field; };
struct IndexExpr { ExprId object; std::vector<ExprId> indices; };
struct StringSliceExpr { ExprId string, begin, end; };
struct BlockExpr {
  ScopeId scope;
  std::vector<StmtId> statements;
  std::optional<ExprId> tail;
};
struct IfExpr {
  ExprId condition, then_block;
  std::optional<ExprId> else_branch; // BlockExpr or nested IfExpr for elseif.
};
struct ValuePattern { ExprId value; };
struct PredicatePattern { ExprId condition; };
struct MatchArm {
  SourceSpan span;
  std::variant<ValuePattern, PredicatePattern> pattern;
  ExprId body;                    // BlockExpr.
};
struct MatchExpr {
  ExprId subject;
  std::vector<MatchArm> arms;
  std::optional<ExprId> else_block;
};
struct AwaitExpr { ExprId task; };
using ExprPayload = std::variant<
  BoolLiteral, CharLiteral, IntLiteral, FloatLiteral, StringLiteral, NoneLiteral,
  ArrayLiteral, DeclRefExpr, ReadExpr, UnaryExpr, BinaryExpr, ConvertExpr,
  MaterializeTemporaryExpr, BindReferenceExpr, AssignExpr, MultiAssignExpr,
  CallExpr, ConstructExpr, FieldExpr, IndexExpr, StringSliceExpr,
  BlockExpr, IfExpr, MatchExpr, AwaitExpr>;
struct Expr { NodeHeader node; ExprInfo info; ExprPayload payload; };

struct ExprStmt { ExprId expression; };
struct DeclStmt { DeclId declaration; };
struct WhileStmt { ExprId condition, body; };
struct ForRangeStmt {
  DeclId variable;                // Readonly value binding, visible in body.
  ScopeId iteration_scope;
  ExprId start, stop, step;       // Defaults materialized as synthetic literals.
  ExprId body;
};
enum class IterableKind { Array, String, StringSlice, Stream };
struct ForEachStmt {
  DeclId variable;
  ScopeId iteration_scope;
  IterableKind kind;
  ExprId iterable, body;
};
struct ReturnStmt { DeclId function; std::optional<ExprId> value; };
struct BreakStmt { StmtId loop; };
struct ContinueStmt { StmtId loop; };
struct YieldStmt { DeclId function; ExprId value; };
using StmtPayload = std::variant<ExprStmt, DeclStmt, WhileStmt, ForRangeStmt,
  ForEachStmt, ReturnStmt, BreakStmt, ContinueStmt, YieldStmt>;
struct Stmt { NodeHeader node; StmtPayload payload; };

enum class BorrowOriginKind {
  LocalSlot, ParameterSlot, ParameterBorrow, StaticStorage, HeapInterior, View
};
enum class LifetimeCheck { ProvenStatic, RequiresRuntimeValidation };
struct BorrowFact {
  BorrowOriginKind origin;
  std::optional<DeclId> root_declaration;
  std::optional<ExprId> owner_value; // Already-evaluated owner, never reevaluated.
  ScopeId use_region;
  std::vector<BorrowId> dependencies;
  LifetimeCheck lifetime_check;
};
struct ParameterEffect { std::uint32_t parameter_index; ParameterEffectKind kind; };
struct FunctionSemanticSummary {
  DeclId function;
  std::vector<ParameterEffect> parameter_effects;
  ParameterEffectKind receiver_effect;
  std::vector<std::uint32_t> returned_borrow_parameters;
  bool may_return_self_borrow;
  bool may_return_static_borrow;
  bool may_return_heap_borrow;
};
struct Import { ModuleId module; SourceSpan span; };
struct Module {
  std::string package_name, module_name;
  ScopeId scope;
  std::vector<Import> imports;
  std::vector<DeclId> declarations;
};
struct SemanticChecks {
  bool names_and_types;
  bool overloads_and_access;
  bool definite_initialization;
  bool static_borrow_lifetimes;
  bool control_flow_and_returns;
  bool async_usage;
};
enum class OpenIssue {
  ArrayShapeProtocol, StringViewABI, RangeAdvanceOverflow, ArrayLiteralStorage,
  AsyncBorrowLifetime, Binary64PrecisionText, ArrayOverloadMangling, RuntimeBoundary
};
enum class PendingDecisionKind { SpecificationQuestion, InterfaceDesign };
struct PendingDecision {
  OpenIssue issue;
  PendingDecisionKind kind;
  NodeId node;
  std::string spec_reference;
  std::string detail;
};
struct ContractVersion { std::uint16_t major, minor; };
struct TranslationUnit {
  ContractVersion contract_version; // This document defines 1.0.
  std::string semantic_baseline;    // Project-assigned revision, not a file path.
  SemanticChecks checks;
  std::vector<SourceFile> files;
  std::vector<Scope> scopes;
  std::vector<Type> types;
  std::vector<Decl> declarations;
  std::vector<Expr> expressions;
  std::vector<Stmt> statements;
  std::vector<BorrowFact> borrows;
  std::vector<FunctionSemanticSummary> function_summaries;
  std::vector<Module> modules;
  std::vector<ModuleId> primary_modules;
  std::vector<PendingDecision> pending_decisions;
};

} // namespace nova::ast::v1
