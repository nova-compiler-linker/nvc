#include "nvc/lowering/Lowering.h"
#include "nvc/ir/Printer.h"
#include "nvc/ir/Verifier.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace nvc::lowering {
namespace {
namespace ast = nova::ast::v1;
using namespace ir;
using diagnostics::DiagnosticBuilder;
using diagnostics::Failure;
using diagnostics::Result;
template<class... Ts> struct Visit : Ts... { using Ts::operator()...; };
template<class... Ts> Visit(Ts...) -> Visit<Ts...>;
struct Rejected { diagnostics::Diagnostic diagnostic; };

class Lowerer final {
public:
  Lowerer(const ast::TranslationUnit& unit, const LoweringOptions& options)
      : unit_(unit), options_(options) {
    output_.context = std::make_unique<Context>();
    output_.module = std::make_unique<ir::Module>(*output_.context, "nova", options.target);
    output_.runtime_abi = options.runtime.version;
    for (const auto& file : unit.files) files_.push_back(sources_.addBuffer(file.display_path, file.utf8_content));
  }
  LoweredModule run();
private:
  const ast::TranslationUnit& unit_;
  const LoweringOptions& options_;
  LoweredModule output_;
  diagnostics::Registry registry_;
  diagnostics::SourceManager sources_;
  std::vector<diagnostics::FileId> files_;
  std::map<std::uint32_t, Function*> functions_;
  std::map<std::uint32_t, const Type*> types_;
  std::map<std::uint32_t, Value*> slots_;
  std::map<std::uint32_t, Value*> globals_;
  std::set<std::uint32_t> primary_, active_expr_, active_stmt_;
  std::set<std::uint32_t> node_ids_;
  Function* function_ = nullptr;
  BasicBlock* block_ = nullptr;
  std::uint32_t function_id_ = 0;
  std::size_t data_count_ = 0;
  struct Loop { BasicBlock* exit; BasicBlock* next; };
  std::map<std::uint32_t, Loop> loops_;
  Function* string_compare_ = nullptr;
  const ast::NodeHeader* current_ = nullptr;

  Context& context() { return *output_.context; }
  ir::Module& module() { return *output_.module; }
  Builder builder() { return Builder(*block_); }
  template<class T, class Id> const T& lookup(const std::vector<T>& table, Id id, const char* name) {
    if (id.value == 0 || id.value > table.size()) fail("lowering.invalid_ast", std::string("invalid ") + name + " ID");
    return table[id.value-1];
  }
  const ast::Expr& expression(ast::ExprId id) { return lookup(unit_.expressions, id, "expression"); }
  const ast::Stmt& statement(ast::StmtId id) { return lookup(unit_.statements, id, "statement"); }
  const ast::Decl& declaration(ast::DeclId id) { return lookup(unit_.declarations, id, "declaration"); }
  const ast::Type& semanticType(ast::TypeId id) { return lookup(unit_.types, id, "type"); }
  const ast::FunctionDecl& function(ast::DeclId id) {
    auto* result = std::get_if<ast::FunctionDecl>(&declaration(id).payload);
    if (!result) fail("lowering.invalid_ast", "callee is not a function");
    return *result;
  }
  const ast::VariableDecl& variable(ast::DeclId id) {
    auto* result = std::get_if<ast::VariableDecl>(&declaration(id).payload);
    if (!result) fail("lowering.invalid_ast", "variable reference does not name a variable");
    return *result;
  }
  [[noreturn]] void fail(const char* id, std::string detail);
  diagnostics::Position position(const ast::NodeHeader* node);
  void validate();
  void validateNode(const ast::NodeHeader& node);
  const Type& type(ast::TypeId id);
  bool builtin(ast::TypeId id, ast::BuiltinKind kind);
  bool sameType(ast::TypeId a, ast::TypeId b) { return &type(a) == &type(b); }
  const Type& stringType() { return context().structureType({&context().pointerType(), &context().intType(64)}); }
  ConstantInt& integer(unsigned width, std::int64_t value) { return context().integer(context().intType(width), static_cast<std::uint64_t>(value)); }
  ConstantFloat& floating(double value) { std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); return context().floating(bits); }
  Instruction& mark(Instruction& instruction);
  Instruction& slot(const Type& type) { return function_->blocks().front()->insertAlloca(type); }
  Value& stringLiteral(const std::string& bytes);
  Value& stringPart(Value& string, unsigned index);
  Value& assembleString(Value& pointer, Value& length);
  Function& runtime(const std::string& symbol, const Type& result, const std::vector<const Type*>& parameters,
                    const std::string& signature, const std::string& contract);
  void trap(const char* semantic_code, std::int32_t numeric_code);
  void guard(Value& bad, const char* semantic_code, std::int32_t numeric_code);
  Value& checkedInteger(ast::BinaryOp op, Value& left, Value& right);
  Value& compare(ast::BinaryOp op, Value& left, Value& right, ast::TypeId operand_type);
  Value& stringCompare(Value& left, Value& right);
  void declareFunctions();
  void lowerFunction(ast::DeclId id);
  std::string symbol(ast::DeclId id);
  std::string typeEncoding(ast::TypeId id);
  std::string signature(const Function& function);
  Value* emit(ast::ExprId id);
  Value* emitPayload(const ast::Expr& expression);
  Value& requireValue(Value* value) { if (!value) fail("lowering.invalid_ast", "void expression used as a value"); return *value; }
  void emit(ast::StmtId id);
  Value* lowerBlock(const ast::BlockExpr& block);
  Value* lowerIf(const ast::IfExpr& expression, const ast::ExprInfo& info);
  Value* lowerMatch(const ast::MatchExpr& expression, const ast::ExprInfo& info);
  Value* lowerCall(const ast::CallExpr& call);
  Value* lowerBuiltin(const ast::CallExpr& call);
  void local(ast::DeclId id);
  void lowerWhile(ast::StmtId id, const ast::WhileStmt& loop);
  void lowerRange(ast::StmtId id, const ast::ForRangeStmt& loop);
  void lowerEach(ast::StmtId id, const ast::ForEachStmt& loop);
};

diagnostics::Position Lowerer::position(const ast::NodeHeader* node) {
  if (!node || node->span.file.value == 0 || node->span.file.value > files_.size()) return {};
  const auto& file = unit_.files[node->span.file.value-1];
  if (node->span.begin > file.utf8_content.size()) return {};
  return sources_.resolve({files_[node->span.file.value-1], node->span.begin});
}
[[noreturn]] void Lowerer::fail(const char* id, std::string detail) {
  auto diagnostic = DiagnosticBuilder(registry_.get(id), position(current_));
  diagnostic << detail;
  if (function_) diagnostic.context({"function", function_->name(), {}});
  throw Rejected{diagnostic.build()};
}
void Lowerer::validateNode(const ast::NodeHeader& node) {
  current_ = &node;
  if (!node.id.value || !node_ids_.insert(node.id.value).second) fail("lowering.invalid_ast", "duplicate or zero NodeId");
  const auto& file = lookup(unit_.files, node.span.file, "source file");
  if (node.span.begin > node.span.end || node.span.end > file.utf8_content.size()) fail("lowering.invalid_ast", "source span outside UTF-8 buffer");
}
bool Lowerer::builtin(ast::TypeId id, ast::BuiltinKind kind) {
  const auto* value = std::get_if<ast::BuiltinType>(&semanticType(id)); return value && value->kind == kind;
}
const Type& Lowerer::type(ast::TypeId id) {
  const auto found = types_.find(id.value); if (found != types_.end()) return *found->second;
  const auto* value = std::get_if<ast::BuiltinType>(&semanticType(id));
  const Type* result = nullptr;
  if (value) switch (value->kind) {
  case ast::BuiltinKind::Void: result = &context().voidType(); break;
  case ast::BuiltinKind::Bool: result = &context().intType(1); break;
  case ast::BuiltinKind::Char: result = &context().intType(8); break;
  case ast::BuiltinKind::Int: result = &context().intType(32); break;
  case ast::BuiltinKind::Float: result = &context().doubleType(); break;
  case ast::BuiltinKind::String: result = &stringType(); break;
  }
  if (!result) fail("lowering.runtime_abi", "object/array/task/stream storage protocol is not defined by the selected Runtime ABI");
  types_[id.value] = result; return *result;
}
Instruction& Lowerer::mark(Instruction& instruction) {
  auto source = position(current_);
  if (!source.file.empty()) instruction.setSourceLocation({source.file, static_cast<unsigned>(source.line), static_cast<unsigned>(source.column)});
  return instruction;
}
Value& Lowerer::assembleString(Value& pointer, Value& length) {
  auto& temporary = slot(stringType());
  auto& p = builder().addressElement(temporary, stringType(), {0}); mark(builder().store(pointer, p));
  auto& n = builder().addressElement(temporary, stringType(), {1}); mark(builder().store(length, n));
  return mark(builder().load(stringType(), temporary));
}
Value& Lowerer::stringLiteral(const std::string& bytes) {
  auto& data = module().addData(".nova.bytes." + std::to_string(data_count_++), bytes);
  return assembleString(data, integer(64, static_cast<std::int64_t>(bytes.size())));
}
Value& Lowerer::stringPart(Value& string, unsigned index) {
  auto& temporary = slot(stringType()); builder().store(string, temporary);
  auto& address = builder().addressElement(temporary, stringType(), {index});
  return builder().load(stringType().elementType(index), address);
}
Function& Lowerer::runtime(const std::string& name, const Type& result, const std::vector<const Type*>& parameters,
                           const std::string& sig, const std::string& contract) {
  if (name.empty() || options_.runtime.version.empty()) fail("lowering.runtime_abi", "missing Runtime ABI binding: " + contract);
  for (const auto& function : module().functions()) if (function->name() == name) {
    if (&function->returnType() != &result || function->arguments().size() != parameters.size()) fail("lowering.runtime_abi", "runtime symbol signature collision");
    for (std::size_t i = 0; i < parameters.size(); ++i) if (&function->argument(i).type() != parameters[i]) fail("lowering.runtime_abi", "runtime symbol parameter collision");
    return *function;
  }
  auto& function = module().addFunction(name, result, parameters, true);
  output_.requirements.push_back({name, sig, contract}); return function;
}
void Lowerer::trap(const char* semantic_code, std::int32_t numeric_code) {
  const auto source = position(current_);
  auto& file = stringLiteral(source.file);
  auto& file_address = slot(stringType()); builder().store(file, file_address);
  auto& message = stringLiteral(std::string(semantic_code) + " at " + source.file + ":" + std::to_string(source.line) + ":" + std::to_string(source.column));
  auto& target = runtime(options_.runtime.trap_symbol, context().voidType(),
    {&context().intType(32), &context().pointerType(), &context().intType(32), &stringType()},
    "void(i32, ptr<const {ptr,i64}>, i32, {ptr,i64})",
    "flush stdout; diagnose semantic code and UTF-8 source location; terminate immediately without cleanup");
  mark(builder().call(target, {&integer(32, numeric_code), &file_address, &integer(32, static_cast<std::int64_t>(source.line)), &message}));
  builder().unreachable();
}
void Lowerer::guard(Value& bad, const char* code, std::int32_t numeric_code) {
  auto& failed = function_->addBlock(); auto& next = function_->addBlock();
  mark(builder().conditionalBranch(bad, failed, next));
  block_ = &failed; trap(code, numeric_code); block_ = &next;
}
Value& Lowerer::checkedInteger(ast::BinaryOp op, Value& left, Value& right) {
  if (!left.type().isInteger() || left.type().bits() != 32 || &left.type() != &right.type()) fail("lowering.invalid_ast", "integer arithmetic requires explicit int operands");
  if (op == ast::BinaryOp::Divide || op == ast::BinaryOp::Remainder) {
    if (right.kind() == ValueKind::ConstantInt && static_cast<ConstantInt&>(right).bits() == 0) fail("NOVA-R-INT-OVERFLOW", "integer division or remainder by zero");
    auto& zero = builder().compare(Predicate::EQ, right, integer(32, 0));
    auto& min = builder().compare(Predicate::EQ, left, integer(32, std::numeric_limits<std::int32_t>::min()));
    auto& minus_one = builder().compare(Predicate::EQ, right, integer(32, -1));
    auto& overflow = builder().binary(Opcode::And, min, minus_one);
    auto& invalid = builder().binary(Opcode::Or, zero, overflow);
    guard(invalid, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
    return mark(builder().binary(op == ast::BinaryOp::Divide ? Opcode::SDiv : Opcode::SRem, left, right));
  }
  auto& a = builder().cast(Opcode::SExt, left, context().intType(64));
  auto& b = builder().cast(Opcode::SExt, right, context().intType(64));
  Opcode opcode = op == ast::BinaryOp::Add ? Opcode::Add : op == ast::BinaryOp::Subtract ? Opcode::Sub : Opcode::Mul;
  auto& wide = builder().binary(opcode, a, b);
  auto& low = builder().compare(Predicate::SLT, wide, integer(64, std::numeric_limits<std::int32_t>::min()));
  auto& high = builder().compare(Predicate::SGT, wide, integer(64, std::numeric_limits<std::int32_t>::max()));
  auto& overflow = builder().binary(Opcode::Or, low, high);
  guard(overflow, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
  return mark(builder().cast(Opcode::Trunc, wide, context().intType(32)));
}

void Lowerer::validate() {
  if (unit_.contract_version.major != 1 || unit_.contract_version.minor != 0 || unit_.semantic_baseline != semanticBaseline)
    fail("lowering.invalid_ast", "unsupported AST contract or semantic baseline");
  const auto& checks = unit_.checks;
  if (!checks.names_and_types || !checks.overloads_and_access || !checks.definite_initialization ||
      !checks.static_borrow_lifetimes || !checks.control_flow_and_returns || !checks.async_usage)
    fail("lowering.invalid_ast", "Typed AST has incomplete frontend semantic checks");
  if (options_.target.triple.empty() || options_.target.triple.compare(0, 7, "x86_64-") != 0)
    fail("lowering.target", "an explicit x86_64 target triple is required");
  if (unit_.primary_modules.empty()) fail("lowering.invalid_ast", "no primary module selected");
  for (auto id : unit_.primary_modules) {
    lookup(unit_.modules, id, "primary module");
    if (!primary_.insert(id.value).second) fail("lowering.invalid_ast", "duplicate primary module");
  }
  for (const auto& scope : unit_.scopes) {
    lookup(unit_.modules, scope.module, "scope module");
    std::set<std::uint32_t> chain;
    auto parent = scope.parent;
    while (parent) {
      if (!chain.insert(parent->value).second) fail("lowering.invalid_ast", "scope parent cycle");
      parent = lookup(unit_.scopes, *parent, "parent scope").parent;
    }
  }
  if (!unit_.pending_decisions.empty()) fail("lowering.pending", unit_.pending_decisions.front().spec_reference + ": " + unit_.pending_decisions.front().detail);
  for (const auto& d : unit_.declarations) {
    validateNode(d.node);
    lookup(unit_.modules, d.module, "declaration module"); lookup(unit_.scopes, d.scope, "declaration scope");
    if (d.name.empty()) fail("lowering.invalid_ast", "empty declaration name");
    if (d.owner_class && !std::holds_alternative<ast::ClassDecl>(declaration(*d.owner_class).payload)) fail("lowering.invalid_ast", "owner_class is not a class");
    std::visit(Visit{
      [&](const ast::VariableDecl& v) { semanticType(v.type); if (v.initializer) expression(*v.initializer); },
      [&](const ast::FunctionDecl& f) {
        semanticType(f.result.type); lookup(unit_.scopes, f.function_scope, "function scope");
        if (f.body && !std::holds_alternative<ast::BlockExpr>(expression(*f.body).payload)) fail("lowering.invalid_ast", "function body must be a block");
        std::set<std::uint32_t> parameters;
        for (auto p : f.parameters) {
          if (!parameters.insert(p.value).second || variable(p).storage != ast::Storage::Parameter) fail("lowering.invalid_ast", "invalid or duplicate function parameter");
        }
        if (f.self_parameter && variable(*f.self_parameter).parameter_role != ast::ParameterRole::Self) fail("lowering.invalid_ast", "invalid self parameter");
        if (f.overrides) function(*f.overrides);
        if (f.linkage == ast::Linkage::ImportedNative && f.execution != ast::ExecutionKind::Sync) fail("lowering.invalid_ast", "native function cannot be async");
      },
      [&](const ast::ClassDecl& c) { if (c.base) declaration(c.base->declaration); for (auto member : c.members) declaration(member); },
      [&](const ast::TypeAliasDecl& t) { semanticType(t.canonical_type); }
    }, d.payload);
  }
  for (const auto& e : unit_.expressions) {
    validateNode(e.node); semanticType(e.info.type);
    if (e.info.borrow) lookup(unit_.borrows, *e.info.borrow, "borrow");
    auto expr = [&](ast::ExprId id) { expression(id); };
    std::visit(Visit{
      [&](const ast::DeclRefExpr& n) { declaration(n.declaration); },
      [&](const ast::ReadExpr& n) { expr(n.place); },
      [&](const ast::UnaryExpr& n) { expr(n.operand); },
      [&](const ast::BinaryExpr& n) { expr(n.left); expr(n.right); },
      [&](const ast::ConvertExpr& n) { expr(n.operand); },
      [&](const ast::MaterializeTemporaryExpr& n) { expr(n.value); lookup(unit_.scopes, n.lifetime_scope, "temporary scope"); },
      [&](const ast::BindReferenceExpr& n) { expr(n.place); },
      [&](const ast::AssignExpr& n) { expr(n.target); expr(n.value); },
      [&](const ast::MultiAssignExpr& n) { if (n.targets.size() != n.values.size() || n.targets.empty()) fail("lowering.invalid_ast", "multi-assignment count mismatch"); for (auto id : n.targets) expr(id); for (auto id : n.values) expr(id); },
      [&](const ast::CallExpr& n) { function(n.callee); lookup(unit_.scopes, n.call_scope, "call scope"); if (n.receiver) expr(*n.receiver); for (const auto& a : n.arguments) expr(a.expression); if (n.task_owner) lookup(unit_.scopes, *n.task_owner, "task owner"); },
      [&](const ast::ConstructExpr& n) { declaration(n.class_decl); function(n.constructor); for (const auto& a : n.arguments) expr(a.expression); },
      [&](const ast::FieldExpr& n) { expr(n.object); variable(n.field); },
      [&](const ast::IndexExpr& n) { expr(n.object); if (n.indices.empty()) fail("lowering.invalid_ast", "empty index list"); for (auto i : n.indices) expr(i); },
      [&](const ast::StringSliceExpr& n) { expr(n.string); expr(n.begin); expr(n.end); },
      [&](const ast::BlockExpr& n) { lookup(unit_.scopes, n.scope, "block scope"); for (auto id : n.statements) statement(id); if (n.tail) expr(*n.tail); },
      [&](const ast::IfExpr& n) { expr(n.condition); expr(n.then_block); if (n.else_branch) expr(*n.else_branch); },
      [&](const ast::MatchExpr& n) { expr(n.subject); for (const auto& arm : n.arms) { expr(arm.body); std::visit([&](const auto& p) { using T = std::decay_t<decltype(p)>; if constexpr(std::is_same_v<T, ast::ValuePattern>) expr(p.value); else expr(p.condition); }, arm.pattern); } if (n.else_block) expr(*n.else_block); },
      [&](const ast::AwaitExpr& n) { expr(n.task); },
      [&](const ast::ArrayLiteral& n) { for (auto id : n.elements) expr(id); },
      [&](const auto&) {}
    }, e.payload);
  }
  for (const auto& s : unit_.statements) {
    validateNode(s.node);
    std::visit(Visit{
      [&](const ast::ExprStmt& n) { expression(n.expression); },
      [&](const ast::DeclStmt& n) { declaration(n.declaration); },
      [&](const ast::WhileStmt& n) { expression(n.condition); expression(n.body); },
      [&](const ast::ForRangeStmt& n) { variable(n.variable); expression(n.start); expression(n.stop); expression(n.step); expression(n.body); lookup(unit_.scopes, n.iteration_scope, "iteration scope"); },
      [&](const ast::ForEachStmt& n) { variable(n.variable); expression(n.iterable); expression(n.body); lookup(unit_.scopes, n.iteration_scope, "iteration scope"); },
      [&](const ast::ReturnStmt& n) { function(n.function); if (n.value) expression(*n.value); },
      [&](const ast::BreakStmt& n) { statement(n.loop); },
      [&](const ast::ContinueStmt& n) { statement(n.loop); },
      [&](const ast::YieldStmt& n) { function(n.function); expression(n.value); }
    }, s.payload);
  }
  for (const auto& borrow : unit_.borrows) {
    if (borrow.root_declaration) declaration(*borrow.root_declaration);
    if (borrow.owner_value) expression(*borrow.owner_value);
    lookup(unit_.scopes, borrow.use_region, "borrow use region");
    for (auto dep : borrow.dependencies) lookup(unit_.borrows, dep, "borrow dependency");
  }
  for (const auto& m : unit_.modules) { lookup(unit_.scopes, m.scope, "module scope"); for (auto d : m.declarations) declaration(d); for (const auto& i : m.imports) lookup(unit_.modules, i.module, "import module"); }
  current_ = nullptr;
}
std::string Lowerer::typeEncoding(ast::TypeId id) {
  if (const auto* b = std::get_if<ast::BuiltinType>(&semanticType(id))) {
    static const char* codes[] = {"v", "b", "c", "i", "f", "s"};
    return codes[static_cast<unsigned>(b->kind)];
  }
  fail("lowering.runtime_abi", "non-scalar symbol encoding requires a resolved object ABI");
}
std::string Lowerer::symbol(ast::DeclId id) {
  const auto& d = declaration(id); const auto& f = function(id);
  auto override = options_.symbols.find(id.value);
  if (override != options_.symbols.end()) {
    if (override->second.empty()) fail("lowering.invalid_ast", "empty symbol override");
    return override->second;
  }
  if (f.linkage == ast::Linkage::ImportedNative) fail("lowering.runtime_abi", "native symbol mapping must be explicit");
  const auto& m = lookup(unit_.modules, d.module, "symbol module");
  auto encode = [](const std::string& name) { return std::to_string(name.size()) + name; };
  std::string name = "_NV" + encode(m.package_name) + encode(m.module_name);
  if (d.owner_class) name += encode(declaration(*d.owner_class).name);
  name += encode(d.name) + "_";
  if (f.execution != ast::ExecutionKind::Sync) name += 'A';
  if (f.parameters.empty()) name += 'v';
  for (auto p : f.parameters) {
    const auto& v = variable(p);
    auto encoding = typeEncoding(v.type);
    if (v.binding != ast::BindingMode::Value) encoding = "R" + encoding;
    name += encoding;
  }
  return name + 'E';
}
std::string Lowerer::signature(const Function& function) {
  // IR's printer remains authoritative; this is a compact export manifest.
  auto name = [](const Type& t) {
    if (t.isVoid()) return std::string("void");
    if (t.isInteger()) return "i" + std::to_string(t.bits());
    if (t.kind() == TypeKind::Double) return std::string("double");
    if (t.kind() == TypeKind::Pointer) return std::string("ptr");
    return std::string("{ptr,i64}");
  };
  std::string text = name(function.returnType()) + "(";
  for (std::size_t i = 0; i < function.arguments().size(); ++i) { if (i) text += ','; text += name(function.argument(i).type()); }
  return text + ')';
}
void Lowerer::declareFunctions() {
  for (std::uint32_t i = 1; i <= unit_.declarations.size(); ++i) {
    const auto& d = unit_.declarations[i-1]; current_ = &d.node;
    const auto* f = std::get_if<ast::FunctionDecl>(&d.payload); if (!f || f->builtin != ast::BuiltinOperation::None) continue;
    const bool define = primary_.count(d.module.value) && f->body.has_value();
    if (f->execution != ast::ExecutionKind::Sync) fail("lowering.runtime_abi", "task creation, suspended-frame roots and resume ABI are not specified in the selected runtime profile");
    if (f->is_constructor || f->self_parameter) fail("lowering.runtime_abi", "class allocation/GC ABI is not specified in the selected runtime profile");
    std::vector<const Type*> parameters;
    for (auto p : f->parameters) {
      const auto& v = variable(p);
      const bool address = v.binding != ast::BindingMode::Value ||
        (f->linkage == ast::Linkage::ImportedNative && builtin(v.type, ast::BuiltinKind::String));
      parameters.push_back(address ? &context().pointerType() : &type(v.type));
    }
    if (f->linkage == ast::Linkage::ImportedNative && builtin(f->result.type, ast::BuiltinKind::String))
      fail("lowering.runtime_abi", "native string result ownership protocol is not specified");
    const auto& result = f->result.mode == ast::ResultMode::Value ? type(f->result.type) : context().pointerType();
    auto& ir_function = module().addFunction(symbol({i}), result, parameters, !define,
      define && f->linkage == ast::Linkage::Internal ? ir::Linkage::Internal : ir::Linkage::External);
    functions_[i] = &ir_function;
    if (define && f->linkage == ast::Linkage::Exported) output_.exports.push_back({i, ir_function.name(), signature(ir_function)});
  }
}
void Lowerer::local(ast::DeclId id) {
  const auto& d = declaration(id);
  if (std::holds_alternative<ast::TypeAliasDecl>(d.payload)) return;
  const auto& v = variable(id);
  if (v.storage != ast::Storage::Local || slots_.count(id.value)) fail("lowering.invalid_ast", "invalid or repeated local declaration");
  if (v.binding != ast::BindingMode::Value) {
    if (!v.initializer) fail("lowering.invalid_ast", "reference local lacks initializer");
    auto& address = requireValue(emit(*v.initializer));
    if (address.type().kind() != TypeKind::Pointer || expression(*v.initializer).info.category != ast::Category::Borrow)
      fail("lowering.invalid_ast", "reference initializer must produce a borrow address");
    slots_[id.value] = &address; return;
  }
  auto& address = slot(type(v.type)); slots_[id.value] = &address;
  if (v.initializer) {
    if (!sameType(v.type, expression(*v.initializer).info.type) || expression(*v.initializer).info.category != ast::Category::Value)
      fail("lowering.invalid_ast", "initializer requires explicit conversion to the local value type");
    auto* initial = emit(*v.initializer);
    if (!block_->terminated()) mark(builder().store(requireValue(initial), address));
  }
}
void Lowerer::lowerFunction(ast::DeclId id) {
  function_id_ = id.value; function_ = functions_.at(id.value); block_ = &function_->addBlock();
  slots_.clear(); loops_.clear();
  const auto& f = function(id);
  for (std::size_t i = 0; i < f.parameters.size(); ++i) {
    const auto pid = f.parameters[i]; const auto& v = variable(pid);
    if (v.binding != ast::BindingMode::Value) slots_[pid.value] = &function_->argument(i);
    else {
      auto& address = slot(type(v.type)); slots_[pid.value] = &address;
      if (f.linkage == ast::Linkage::ImportedNative && builtin(v.type, ast::BuiltinKind::String))
        builder().store(builder().load(stringType(), function_->argument(i)), address);
      else builder().store(function_->argument(i), address);
    }
  }
  (void)emit(*f.body);
  if (!block_->terminated()) {
    if (!function_->returnType().isVoid()) fail("lowering.invalid_ast", "non-void function has a reachable fallthrough");
    builder().retVoid();
  }
  function_ = nullptr; block_ = nullptr; function_id_ = 0;
}
LoweredModule Lowerer::run() {
  validate(); declareFunctions();
  // Global values are compile-time constants; evaluating mutable initializers at
  // module-load time would silently change Nova semantics.
  for (std::uint32_t i = 1; i <= unit_.declarations.size(); ++i) {
    const auto& d = unit_.declarations[i-1];
    const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
    if (v && primary_.count(d.module.value) && (v->storage == ast::Storage::GlobalConstant || v->storage == ast::Storage::StaticField)) {
      current_ = &d.node;
      if (!v->initializer) fail("lowering.invalid_ast", "global constant lacks initializer");
      const auto& initial = expression(*v->initializer);
      std::uint64_t bits = 0;
      if (auto* n = std::get_if<ast::IntLiteral>(&initial.payload)) bits = static_cast<std::uint64_t>(n->value);
      else if (auto* n = std::get_if<ast::BoolLiteral>(&initial.payload)) bits = n->value;
      else if (auto* n = std::get_if<ast::CharLiteral>(&initial.payload)) bits = n->value;
      else fail("lowering.capability", "non-literal global constant evaluation is not implemented");
      auto encode = [](const std::string& s) { return std::to_string(s.size()) + s; };
      const auto& m = lookup(unit_.modules, d.module, "global module");
      std::string name = "_NVG" + encode(m.package_name) + encode(m.module_name);
      if (d.owner_class) name += encode(declaration(*d.owner_class).name);
      name += encode(d.name);
      globals_[i] = &module().addGlobal(name, type(v->type), bits, true,
        d.visibility == ast::Visibility::Public ? ir::Linkage::External : ir::Linkage::Internal);
    }
  }
  // Keep a stable definition list: runtime/helper declaration insertion may grow
  // the module function vector while a body is being emitted.
  std::vector<ast::DeclId> definitions;
  for (const auto& item : functions_) if (!item.second->isDeclaration()) definitions.push_back({item.first});
  for (auto id : definitions) lowerFunction(id);
  current_ = nullptr;
  const auto diagnostics = ir::verify(module());
  if (!diagnostics.empty()) fail("lowering.invalid_ir", diagnostics.front().message);
  return std::move(output_);
}
