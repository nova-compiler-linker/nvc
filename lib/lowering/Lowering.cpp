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
