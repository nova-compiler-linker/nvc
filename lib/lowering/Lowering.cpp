#include "nvc/lowering/Lowering.h"
#include "nvc/ir/Printer.h"
#include "nvc/ir/Verifier.h"

#include <algorithm>
#include <cstring>
#include <cmath>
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

// True for addresses that point into the current function's stack frame.  Such
// addresses are not GC-managed and must not be registered as roots.  Alloca and
// its pointer-offset derivatives are the only stack address producers in this
// IR subset.
bool stackAddress(const Value& value) {
  if (value.kind() != ValueKind::Instruction) return false;
  const auto& instruction = static_cast<const Instruction&>(value);
  if (instruction.opcode() == Opcode::Alloca) return true;
  if (instruction.opcode() == Opcode::GEP || instruction.opcode() == Opcode::PointerOffset)
    return stackAddress(instruction.operand(0));
  return false;
}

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
  void noteAbiUse(ast::DeclId declaration, std::string operation, std::string member = {},
                  std::optional<std::size_t> slot = {}) {
    if(options_.abi_record) output_.abi_uses.push_back({declaration.value,std::move(operation),
        std::move(member),slot,current_?current_->span:ast::SourceSpan{}});
  }
  diagnostics::Registry registry_;
  diagnostics::SourceManager sources_;
  std::vector<diagnostics::FileId> files_;
  std::map<std::uint32_t, Function*> functions_;
  std::map<std::uint32_t, const Type*> types_;
  std::map<std::uint32_t, Value*> slots_;
  // Declarations whose address is the root of a borrow fact or a reference
  // binding.  Only these slots need region registration; scalar slots that are
  // never borrowed can stay in SSA and must not escape through region_bind.
  std::set<std::uint32_t> borrowed_slots_;
  std::set<std::uint32_t> stack_variables_;
  std::set<std::uint32_t> stack_expressions_;
  std::set<std::uint32_t> stack_classes_;
  std::map<std::uint32_t, std::size_t> class_constructs_, class_stack_constructs_;
  std::set<std::uint32_t> raw_reference_params_;
  std::optional<std::uint32_t> raw_borrow_id_;
  void collectStackAllocations();
  void collectRawReferences();
  bool parameterEscapes(ast::DeclId parameter);
  bool expressionContains(ast::ExprId id, ast::DeclId declaration, std::set<std::uint32_t>& seen);
  bool localVariableHasSafeUses(ast::DeclId variable);
  bool stackClassSafe(ast::DeclId declaration);
  bool stackArraySafe(ast::TypeId type);
  bool stackValue(ast::ExprId id);
  std::map<std::string, GlobalVariable*> string_globals_;
  // Reuse one scratch aggregate slot per SSA value when extracting fields.
  // String and array values are immutable SSA values, so storing the same
  // aggregate again before a load is redundant and was a major source of
  // allocas in string-heavy functions.
  std::map<const Value*, Value*> aggregate_slots_;
  std::map<std::string, Function*> runtime_symbols_;
  std::uint32_t string_count_ = 0;
  std::map<std::uint32_t, Value*> globals_;
  std::map<std::uint32_t, Value*> evaluated_;
  std::set<const Value*> borrow_handles_;
  std::map<std::uint32_t,Value*> borrow_values_;
  std::vector<Value*> regions_;
  std::map<std::uint32_t,Value*> all_regions_;
  std::map<std::uint32_t,std::size_t> loop_region_depths_;
  std::map<std::uint32_t,Value*> iteration_slots_;
  void iterationSlot(ast::ExprId body,Value& slot) {const auto* block=std::get_if<ast::BlockExpr>(&expression(body).payload);if(!block)fail("lowering_invalid_ast","iteration body must be a block");iteration_slots_[block->scope.value]=&slot;}
  Value& borrowAddress(Value& handle);
  Value& makeBorrow(Value& address, const ast::Expr& expression);
  void leaveRegions(std::size_t depth);

  std::set<std::uint32_t> primary_, active_expr_, active_stmt_;
  std::set<std::uint32_t> node_ids_;
  Function* function_ = nullptr;
  BasicBlock* block_ = nullptr;
  std::uint32_t function_id_ = 0;
  std::size_t data_count_ = 0;
  struct Loop { BasicBlock* exit; BasicBlock* next; };
  std::map<std::uint32_t, Loop> loops_;
  std::map<std::uint32_t, std::pair<std::int64_t, std::int64_t>> loop_bounds_;
  Function* string_compare_ = nullptr;
  Value* roots_ = nullptr;
  std::map<std::uint32_t, Value*> values_;
  bool ctor_preamble_ = false;
  bool managed_needed_ = false, borrowing_needed_ = false;
  bool function_managed_ = false, function_borrowing_ = false;
  bool async_ = false, generator_ = false;
  std::set<std::uint32_t> scan_expr_, scan_stmt_;
  std::set<std::uint32_t> assigned_;
  bool scan_managed_ = false;
  bool scan_borrowing_ = false;
  bool functionNeedsManaged(ast::DeclId id);
  bool functionNeedsBorrowing(ast::DeclId id);
  bool managedType(ast::TypeId id);
  void scanManagedType(ast::TypeId id);
  void scanManagedDecl(ast::DeclId id);
  void scanManagedExpr(ast::ExprId id);
  void scanManagedStmt(ast::StmtId id);
  Value* frame_ = nullptr;
  std::size_t frame_bytes_ = 16, result_offset_ = 16;
  std::vector<std::pair<unsigned, BasicBlock*>> states_;
  std::map<std::uint32_t, std::size_t> parameter_offsets_;
  std::map<const Value*, std::size_t> spill_offsets_;
  std::map<std::uint32_t, Value*> loop_streams_;
  struct ScopeExit { std::uint32_t id; Value* handle; };
  std::vector<ScopeExit> scope_stack_;
  std::map<std::uint32_t, Value*> scope_handles_;
  std::map<std::uint32_t, std::size_t> loop_depths_;
  struct ClassLayout { std::size_t size = 8, alignment = 8, end = 8; std::map<std::uint32_t, std::size_t> fields; std::vector<std::uint32_t> methods; std::vector<std::size_t> pointers{0}; };
  std::map<std::uint32_t, ClassLayout> classes_;
  std::map<std::uint32_t, DataConstant*> vtables_;
  std::set<std::uint32_t> building_classes_;
  Value& rt(const std::string& name, const Type& result, const std::vector<Value*>& args);
  std::size_t sizeOf(const Type& type);
  std::size_t valueSize(ast::TypeId type);
  std::size_t valueAlign(ast::TypeId type);
  ClassLayout& classLayout(ast::DeclId id);
  void rootsEnter();
  void rootsLeave();
  void rootValue(Value& value);
  void initializeRootSlot(Value& address, const Type& type, bool register_root = true);
  Value& heap(std::size_t bytes, std::size_t alignment, const std::vector<std::size_t>& pointers, std::size_t stride = 0, std::size_t repeat = 1);
  Value& offset(Value& address, std::size_t bytes);
  Value& readAt(Value& address, std::size_t bytes, const Type& type);
  void writeAt(Value& address, std::size_t bytes, Value& value);
  Value& objectValue(ast::ExprId id);
  void installVtable(Value& object, ast::DeclId id);
  void initializeFields(ast::DeclId id);
  Value* construct(const ast::ConstructExpr& expression, ast::ExprId id);
  const Type& arrayType() { return context().structureType({&context().pointerType(), &context().pointerType()}); }
  Value& assembleArray(Value& data, Value& shape);
  Value& arrayPart(Value& value, unsigned index);
  Value& shapeValue(Value& shape, std::size_t index);
  Value* arrayLiteral(const ast::ArrayLiteral& literal, ast::TypeId type, ast::ExprId id);
  Value* arrayIndex(const ast::IndexExpr& index);
  void exitScopes(std::size_t depth);
  void suspendOn(Value& ready);
  Value* awaitTask(const ast::AwaitExpr& expression, ast::TypeId result);
  void lowerAsync(ast::DeclId id);
  void spillFrame(Function& function, std::vector<std::size_t>& pointers);
  std::size_t reserveFrame(const Type& type);
  void finishTask(Value* result);

  const ast::NodeHeader* current_ = nullptr;

  Context& context() { return *output_.context; }
  ir::Module& module() { return *output_.module; }
  Builder builder() { return Builder(*block_); }
  template<class T, class Id> const T& lookup(const std::vector<T>& table, Id id, const char* name) {
    if (id.value == 0 || id.value > table.size()) fail("lowering_invalid_ast", std::string("invalid ") + name + " ID");
    return table[id.value-1];
  }
  const ast::Expr& expression(ast::ExprId id) { return lookup(unit_.expressions, id, "expression"); }
  const ast::Stmt& statement(ast::StmtId id) { return lookup(unit_.statements, id, "statement"); }
  const ast::Decl& declaration(ast::DeclId id) { return lookup(unit_.declarations, id, "declaration"); }
  const ast::Type& semanticType(ast::TypeId id) { return lookup(unit_.types, id, "type"); }
  const ast::FunctionDecl& function(ast::DeclId id) {
    auto* result = std::get_if<ast::FunctionDecl>(&declaration(id).payload);
    if (!result) fail("lowering_invalid_ast", "callee is not a function");
    return *result;
  }
  const ast::VariableDecl& variable(ast::DeclId id) {
    auto* result = std::get_if<ast::VariableDecl>(&declaration(id).payload);
    if (!result) fail("lowering_invalid_ast", "variable reference does not name a variable");
    return *result;
  }
  [[noreturn]] void fail(const char* id, std::string detail);
  diagnostics::Position position(const ast::NodeHeader* node);
  void validate();
  void validateNode(const ast::NodeHeader& node);
  const Type& type(ast::TypeId id);
  bool builtin(ast::TypeId id, ast::BuiltinKind kind);
  bool sameType(ast::TypeId a, ast::TypeId b);
  bool parameterType(ast::TypeId argument, ast::TypeId parameter);
  const Type& stringType() { return context().structureType({&context().pointerType(), &context().intType(64)}); }
  ConstantInt& integer(unsigned width, std::int64_t value) { return context().integer(context().intType(width), static_cast<std::uint64_t>(value)); }
  ConstantFloat& floating(double value) { std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); return context().floating(bits); }
  Instruction& mark(Instruction& instruction);
  Instruction& slot(const Type& type) { return function_->blocks().front()->insertAlloca(type); }
  Value& stringLiteral(const std::string& bytes);
  GlobalVariable& stringGlobal(const std::string& bytes);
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
  void entrypoint();
  void lowerFunction(ast::DeclId id);
  std::string symbol(ast::DeclId id);
  std::string typeEncoding(ast::TypeId id);
  std::string semanticName(ast::TypeId id);
  std::string signature(const Function& function);
  struct Constant { ast::TypeId type; std::variant<std::int64_t, double, std::string, std::vector<Constant>> value; };
  std::set<std::uint32_t> constant_active_;
  Constant evaluateConstant(ast::ExprId id);
  GlobalVariable& constantGlobal(std::string name, ast::TypeId type, const Constant& value, bool constant, ir::Linkage linkage);
  Value* emit(ast::ExprId id);
  Value* emitPayload(const ast::Expr& expression, ast::ExprId id);
  Value& requireValue(Value* value) { if (!value) fail("lowering_invalid_ast", "void expression used as a value"); return *value; }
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
  auto value = diagnostic.build();
  if (std::string(id)=="nova_integer_overflow") value.id="NOVA-R-INT-OVERFLOW";
  if (std::string(id)=="nova_zero_step") value.id="NOVA-R-ZERO-STEP";
  if (std::string(id)=="nova_conversion") value.id="NOVA-R-CONVERSION";
  throw Rejected{std::move(value)};
}
void Lowerer::validateNode(const ast::NodeHeader& node) {
  current_ = &node;
  if(static_cast<unsigned>(node.origin)>static_cast<unsigned>(ast::SourceOrigin::Synthesized))fail("lowering_invalid_ast","unknown source origin");
  if (!node.id.value || !node_ids_.insert(node.id.value).second) fail("lowering_invalid_ast", "duplicate or zero NodeId");
  const auto& file = lookup(unit_.files, node.span.file, "source file");
  if (node.span.begin > node.span.end || node.span.end > file.utf8_content.size()) fail("lowering_invalid_ast", "source span outside UTF-8 buffer");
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
  if (!result) {
    const auto& semantic = semanticType(id);
    if (std::holds_alternative<ast::ClassType>(semantic) || std::holds_alternative<ast::TaskType>(semantic) || std::holds_alternative<ast::StreamType>(semantic)) result = &context().pointerType();
    else result = &arrayType();
  }
  types_[id.value] = result; return *result;
}
Instruction& Lowerer::mark(Instruction& instruction) {
  if (instruction.opcode() == Opcode::Load || instruction.opcode() == Opcode::Store) instruction.setAlignment(1);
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
  // Literal bytes are immutable. Keeping one internal global per distinct
  // literal avoids rebuilding a stack aggregate for every use, and lets
  // source-location strings be shared by trap and borrow checks.
  auto& global = stringGlobal(bytes);
  return mark(builder().load(stringType(), global));
}
GlobalVariable& Lowerer::stringGlobal(const std::string& bytes) {
  auto found = string_globals_.find(bytes);
  if (found != string_globals_.end()) return *found->second;
  auto& data = module().addData(".nova.bytes." + std::to_string(data_count_++), bytes);
  auto& global = module().addStringGlobal(".nova.str." + std::to_string(string_count_++),
                                           stringType(), data, true, ir::Linkage::Internal);
  string_globals_[bytes] = &global;
  return global;
}
Value& Lowerer::stringPart(Value& string, unsigned index) {
  auto found = aggregate_slots_.find(&string);
  Value* temporary = nullptr;
  if (found == aggregate_slots_.end()) {
    auto& created = slot(stringType());
    aggregate_slots_[&string] = &created;
    temporary = &created;
  } else temporary = found->second;
  builder().store(string, *temporary);
  auto& address = builder().addressElement(*temporary, stringType(), {index});
  return builder().load(stringType().elementType(index), address);
}
Function& Lowerer::runtime(const std::string& name, const Type& result, const std::vector<const Type*>& parameters,
                           const std::string& sig, const std::string& contract) {
  if (name.empty() || options_.runtime.version.empty()) fail("lowering_runtime_abi", "missing Runtime ABI binding: " + contract);
  auto check = [&](Function& function) {
    if (&function.returnType() != &result || function.arguments().size() != parameters.size()) fail("lowering_runtime_abi", "runtime symbol signature collision");
    for (std::size_t i = 0; i < parameters.size(); ++i) if (&function.argument(i).type() != parameters[i]) fail("lowering_runtime_abi", "runtime symbol parameter collision");
  };
  const auto cached = runtime_symbols_.find(name);
  if (cached != runtime_symbols_.end()) {
    check(*cached->second);
    return *cached->second;
  }
  for (const auto& function : module().functions()) if (function->name() == name) {
    check(*function);
    runtime_symbols_[name] = function.get();
    return *function;
  }
  auto& function = module().addFunction(name, result, parameters, true);
  if(result.isInteger()&&result.bits()<=8)function.setReturnZeroExtend(true);
  (void)sig; output_.requirements.push_back({name, signature(function), contract});
  runtime_symbols_[name] = &function;
  return function;
}
void Lowerer::trap(const char* semantic_code, std::int32_t numeric_code) {
  const auto source = position(current_);
  auto& file = stringGlobal(source.file);
  auto end = source;
  if (current_) end = sources_.resolve({files_[current_->span.file.value-1], current_->span.end});
  auto& message = stringGlobal(std::string(semantic_code) + " at " + source.file + ":" + std::to_string(source.line) + ":" + std::to_string(source.column) +
    "-" + std::to_string(end.line) + ":" + std::to_string(end.column) + (function_ ? " in " + function_->name() : ""));
  auto& target = runtime(options_.runtime.trap_symbol, context().voidType(),
    {&context().intType(32), &context().pointerType(), &context().intType(32), &stringType()},
    "void(i32, ptr<const {ptr,i64}>, i32, {ptr,i64})",
    "flush stdout; diagnose semantic code and UTF-8 source location; terminate immediately without cleanup");
  auto& loaded = mark(builder().load(stringType(), message));
  mark(builder().call(target, {&integer(32, numeric_code), &file, &integer(32, static_cast<std::int64_t>(source.line)), &loaded}));
  builder().unreachable();
}
void Lowerer::guard(Value& bad, const char* code, std::int32_t numeric_code) {
  auto& failed = function_->addBlock(); auto& next = function_->addBlock();
  mark(builder().conditionalBranch(bad, failed, next));
  block_ = &failed; trap(code, numeric_code); block_ = &next;
}
Value& Lowerer::checkedInteger(ast::BinaryOp op, Value& left, Value& right) {
  if (!left.type().isInteger() || left.type().bits() != 32 || &left.type() != &right.type()) fail("lowering_invalid_ast", "integer arithmetic requires explicit int operands");
  auto constant = [](Value& value, std::int32_t& out) {
    if (value.kind() != ValueKind::ConstantInt) return false;
    out = static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<ConstantInt&>(value).bits()));
    return true;
  };
  std::int32_t left_value = 0, right_value = 0;
  const bool left_is_constant = constant(left, left_value);
  const bool right_is_constant = constant(right, right_value);
  if (op == ast::BinaryOp::Divide || op == ast::BinaryOp::Remainder) {
    if (right_is_constant) {
      if (right_value == 0) fail("nova_integer_overflow", "NOVA-R-INT-OVERFLOW: integer division or remainder by zero");
      if (right_value == 1) return op == ast::BinaryOp::Divide ? left : integer(32, 0);
      if (right_value != -1) return mark(builder().binary(op == ast::BinaryOp::Divide ? Opcode::SDiv : Opcode::SRem, left, right));
    }
    auto& zero = builder().compare(Predicate::EQ, right, integer(32, 0));
    auto& min = builder().compare(Predicate::EQ, left, integer(32, std::numeric_limits<std::int32_t>::min()));
    auto& minus_one = builder().compare(Predicate::EQ, right, integer(32, -1));
    auto& overflow = builder().binary(Opcode::And, min, minus_one);
    auto& invalid = builder().binary(Opcode::Or, zero, overflow);
    guard(invalid, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
    return mark(builder().binary(op == ast::BinaryOp::Divide ? Opcode::SDiv : Opcode::SRem, left, right));
  }
  // Constant-operand arithmetic uses one-sided range checks and native i32
  // operations instead of widening every operation to i64. This is the same
  // overflow contract with fewer instructions and one trap edge per check.
  if (op == ast::BinaryOp::Add && (right_is_constant || left_is_constant)) {
    Value& variable = right_is_constant ? left : right;
    const std::int32_t amount = right_is_constant ? right_value : left_value;
    if (amount == 0) return variable;
    Value& bound = amount > 0
      ? integer(32, std::numeric_limits<std::int32_t>::max() - amount)
      : integer(32, std::numeric_limits<std::int32_t>::min() - amount);
    auto& bad = amount > 0
      ? builder().compare(Predicate::SGT, variable, bound)
      : builder().compare(Predicate::SLT, variable, bound);
    guard(bad, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
    return mark(builder().binary(Opcode::Add, variable, integer(32, amount)));
  }
  if (op == ast::BinaryOp::Subtract && right_is_constant) {
    if (right_value == 0) return left;
    Value& bound = right_value > 0
      ? integer(32, static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()) + right_value)
      : integer(32, static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()) + right_value);
    auto& bad = right_value > 0
      ? builder().compare(Predicate::SLT, left, bound)
      : builder().compare(Predicate::SGT, left, bound);
    guard(bad, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
    return mark(builder().binary(Opcode::Sub, left, integer(32, right_value)));
  }
  if (op == ast::BinaryOp::Multiply && (right_is_constant || left_is_constant)) {
    Value& variable = right_is_constant ? left : right;
    const std::int32_t amount = right_is_constant ? right_value : left_value;
    if (amount == 0) return integer(32, 0);
    if (amount == 1) return variable;
    if (amount == -1) {
      auto& bad = builder().compare(Predicate::EQ, variable, integer(32, std::numeric_limits<std::int32_t>::min()));
      guard(bad, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
      return mark(builder().binary(Opcode::Sub, integer(32, 0), variable));
    }
    if (amount > 1) {
      auto& high = builder().compare(Predicate::SGT, variable, integer(32, std::numeric_limits<std::int32_t>::max() / amount));
      auto& low = builder().compare(Predicate::SLT, variable, integer(32, std::numeric_limits<std::int32_t>::min() / amount));
      auto& bad = builder().binary(Opcode::Or, high, low);
      guard(bad, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
      return mark(builder().binary(Opcode::Mul, variable, integer(32, amount)));
    }
  }
  auto& a = builder().cast(Opcode::SExt, left, context().intType(64));
  auto& b = builder().cast(Opcode::SExt, right, context().intType(64));
  Opcode opcode = op == ast::BinaryOp::Add ? Opcode::Add : op == ast::BinaryOp::Subtract ? Opcode::Sub : Opcode::Mul;
  auto& wide = builder().binary(opcode, a, b);
  if (op == ast::BinaryOp::Add || op == ast::BinaryOp::Subtract) {
    // The signed i32 result fits iff (wide + 2^31) is in [0, 2^32).  One
    // unsigned compare replaces two signed compares and the OR.
    auto& shifted = builder().binary(Opcode::Add, wide, integer(64, static_cast<std::int64_t>(1) << 31));
    auto& overflow = builder().compare(Predicate::UGT, shifted, integer(64, 0xFFFFFFFFLL));
    guard(overflow, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
  } else {
    auto& low = builder().compare(Predicate::SLT, wide, integer(64, std::numeric_limits<std::int32_t>::min()));
    auto& high = builder().compare(Predicate::SGT, wide, integer(64, std::numeric_limits<std::int32_t>::max()));
    auto& overflow = builder().binary(Opcode::Or, low, high);
    guard(overflow, "NOVA-R-INT-OVERFLOW", options_.runtime.arithmetic_code);
  }
  return mark(builder().cast(Opcode::Trunc, wide, context().intType(32)));
}

void Lowerer::validate() {
  if (unit_.contract_version.major != 1 || unit_.contract_version.minor != 0 || (unit_.semantic_baseline != semanticBaseline && unit_.semantic_baseline != frontendSemanticBaseline))
    fail("lowering_invalid_ast", "unsupported AST contract or semantic baseline");
  const auto& checks = unit_.checks;
  if (!checks.names_and_types || !checks.overloads_and_access || !checks.definite_initialization ||
      !checks.static_borrow_lifetimes || !checks.control_flow_and_returns || !checks.async_usage)
    fail("lowering_invalid_ast", "Typed AST has incomplete frontend semantic checks");
  if (options_.target.triple != "x86_64-unknown-linux-gnu")
    fail("lowering_target", "select the supported x86_64-unknown-linux-gnu backend profile explicitly");
  if (!options_.target.data_layout.empty() && options_.target.data_layout != backendDataLayout)
    fail("lowering_target", "data layout does not match the LLVM-18 x86-64 Linux profile");
  if (unit_.primary_modules.empty()) fail("lowering_invalid_ast", "no primary module selected");
  for (auto id : unit_.primary_modules) {
    lookup(unit_.modules, id, "primary module");
    if (!primary_.insert(id.value).second) fail("lowering_invalid_ast", "duplicate primary module");
  }
  for (const auto& scope : unit_.scopes) {
    if(static_cast<unsigned>(scope.kind)>static_cast<unsigned>(ast::ScopeKind::FullExpression))fail("lowering_invalid_ast","unknown scope kind");
    lookup(unit_.modules, scope.module, "scope module");
    std::set<std::uint32_t> chain;
    auto parent = scope.parent;
    while (parent) {
      if (!chain.insert(parent->value).second) fail("lowering_invalid_ast", "scope parent cycle");
      parent = lookup(unit_.scopes, *parent, "parent scope").parent;
    }
  }
  if (options_.runtime.version != "nova-runtime-v1" || options_.runtime.managed_prefix.empty()) fail("lowering_runtime_abi", "select nova-runtime-v1 and an explicit runtime symbol prefix");
  for (const auto& issue : unit_.pending_decisions) {
    const bool protocol = issue.issue == ast::OpenIssue::ArrayShapeProtocol || issue.issue == ast::OpenIssue::StringViewABI || issue.issue == ast::OpenIssue::ArrayLiteralStorage || issue.issue == ast::OpenIssue::AsyncBorrowLifetime || issue.issue == ast::OpenIssue::RuntimeBoundary;
    if (issue.kind == ast::PendingDecisionKind::InterfaceDesign && protocol) continue;
    if (issue.issue == ast::OpenIssue::RangeAdvanceOverflow && options_.wide_range_induction) continue;
    fail("lowering_pending", issue.spec_reference + ": " + issue.detail);
  }
  for (const auto& t : unit_.types) std::visit(Visit{
    [&](const ast::BuiltinType& n) { if (n.kind > ast::BuiltinKind::String) fail("lowering_invalid_ast", "unknown builtin type"); },
    [&](const ast::ClassType& n) { if (!std::holds_alternative<ast::ClassDecl>(declaration(n.declaration).payload)) fail("lowering_invalid_ast", "class type must name class declaration"); },
    [&](const ast::FixedArrayType& n) {
      semanticType(n.element);
      if (n.dimensions.empty() || builtin(n.element, ast::BuiltinKind::Void) || std::holds_alternative<ast::FixedArrayType>(semanticType(n.element)) || std::holds_alternative<ast::ArrayParameterType>(semanticType(n.element)) || std::holds_alternative<ast::TaskType>(semanticType(n.element)) || std::holds_alternative<ast::StreamType>(semanticType(n.element))) fail("lowering_invalid_ast", "invalid array element/shape type");
      for (auto dimension : n.dimensions) if (!dimension) fail("lowering_invalid_ast", "array dimension must be positive");
    },
    [&](const ast::ArrayParameterType& n) { if(n.element) { semanticType(*n.element); if(builtin(*n.element,ast::BuiltinKind::Void)||std::holds_alternative<ast::FixedArrayType>(semanticType(*n.element))||std::holds_alternative<ast::ArrayParameterType>(semanticType(*n.element))) fail("lowering_invalid_ast","invalid erased-array element"); } },
    [&](const ast::TaskType& n) { function(n.function); semanticType(n.result); },
    [&](const ast::StreamType& n) { function(n.function); semanticType(n.element); if(builtin(n.element,ast::BuiltinKind::Void))fail("lowering_invalid_ast","void stream element"); }
  }, t);
  std::vector<std::vector<std::size_t>> evaluation(unit_.expressions.size()+unit_.statements.size());
  for (const auto& d : unit_.declarations) {
    validateNode(d.node);
    lookup(unit_.modules, d.module, "declaration module"); lookup(unit_.scopes, d.scope, "declaration scope");
    if (d.name.empty()) fail("lowering_invalid_ast", "empty declaration name");
    if (d.owner_class && !std::holds_alternative<ast::ClassDecl>(declaration(*d.owner_class).payload)) fail("lowering_invalid_ast", "owner_class is not a class");
    std::visit(Visit{
      [&](const ast::VariableDecl& v) {
        if(static_cast<unsigned>(v.binding)>static_cast<unsigned>(ast::BindingMode::CallReadOnlyAlias)||static_cast<unsigned>(v.storage)>static_cast<unsigned>(ast::Storage::GlobalConstant))fail("lowering_invalid_ast","unknown variable binding/storage");
        semanticType(v.type); if (v.initializer) expression(*v.initializer);
        if (builtin(v.type, ast::BuiltinKind::Void)) fail("lowering_invalid_ast", "variable cannot have void type");
        if ((std::holds_alternative<ast::TaskType>(semanticType(v.type)) || std::holds_alternative<ast::StreamType>(semanticType(v.type))) && v.storage != ast::Storage::Local) fail("lowering_invalid_ast", "task/stream handles can only be local variables");
        if (std::holds_alternative<ast::ArrayParameterType>(semanticType(v.type)) && v.storage != ast::Storage::Parameter) fail("lowering_invalid_ast", "erased array type can only be a parameter");
      },
      [&](const ast::FunctionDecl& f) {
        if(static_cast<unsigned>(f.result.mode)>static_cast<unsigned>(ast::ResultMode::ReadOnlyBorrow)||static_cast<unsigned>(f.execution)>static_cast<unsigned>(ast::ExecutionKind::Generator)||static_cast<unsigned>(f.linkage)>static_cast<unsigned>(ast::Linkage::ImportedNative)||static_cast<unsigned>(f.builtin)>static_cast<unsigned>(ast::BuiltinOperation::ProcessExit))fail("lowering_invalid_ast","unknown function ABI mode");
        semanticType(f.result.type);
        if (std::holds_alternative<ast::TaskType>(semanticType(f.result.type)) || std::holds_alternative<ast::StreamType>(semanticType(f.result.type))) fail("lowering_invalid_ast", "task/stream cannot be an explicit function result type");
        if (f.execution == ast::ExecutionKind::Generator && (!f.result_type_explicit || builtin(f.result.type, ast::BuiltinKind::Void))) fail("lowering_invalid_ast", "generator must have explicit non-void element type");
        lookup(unit_.scopes, f.function_scope, "function scope");
        if (f.body && !std::holds_alternative<ast::BlockExpr>(expression(*f.body).payload)) fail("lowering_invalid_ast", "function body must be a block");
        std::set<std::uint32_t> parameters;
        for (auto p : f.parameters) {
          if (!parameters.insert(p.value).second || variable(p).storage != ast::Storage::Parameter) fail("lowering_invalid_ast", "invalid or duplicate function parameter");
        }
        if (f.self_parameter && variable(*f.self_parameter).parameter_role != ast::ParameterRole::Self) fail("lowering_invalid_ast", "invalid self parameter");
        if (f.overrides) function(*f.overrides);
        if (f.linkage == ast::Linkage::ImportedNative && f.execution != ast::ExecutionKind::Sync) fail("lowering_invalid_ast", "native function cannot be async");
      },
      [&](const ast::ClassDecl& c) { if (c.base) declaration(c.base->declaration); for (auto member : c.members) declaration(member); },
      [&](const ast::TypeAliasDecl& t) { semanticType(t.canonical_type); }
    }, d.payload);
  }
  for (const auto& e : unit_.expressions) {
    validateNode(e.node); semanticType(e.info.type);
    if(static_cast<unsigned>(e.info.category)>static_cast<unsigned>(ast::Category::Void)||static_cast<unsigned>(e.info.completion)>static_cast<unsigned>(ast::Completion::NoNormalCompletion))fail("lowering_invalid_ast","unknown expression category/completion");
    if (e.info.borrow) lookup(unit_.borrows, *e.info.borrow, "borrow");
    const auto index = static_cast<std::size_t>(&e-unit_.expressions.data());
    auto expr = [&](ast::ExprId id) { expression(id); evaluation[index].push_back(id.value-1); };
    std::visit(Visit{
      [&](const ast::DeclRefExpr& n) { declaration(n.declaration); },
      [&](const ast::ReadExpr& n) { expr(n.place); },
      [&](const ast::UnaryExpr& n) { expr(n.operand); },
      [&](const ast::BinaryExpr& n) { expr(n.left); expr(n.right); },
      [&](const ast::ConvertExpr& n) { expr(n.operand); },
      [&](const ast::MaterializeTemporaryExpr& n) { expr(n.value); lookup(unit_.scopes, n.lifetime_scope, "temporary scope"); },
      [&](const ast::BindReferenceExpr& n) { expr(n.place); },
      [&](const ast::AssignExpr& n) { expr(n.target); expr(n.value); },
      [&](const ast::MultiAssignExpr& n) { if (n.targets.size() != n.values.size() || n.targets.empty()) fail("lowering_invalid_ast", "multi-assignment count mismatch"); for (auto id : n.targets) expr(id); for (auto id : n.values) expr(id); },
      [&](const ast::CallExpr& n) { function(n.callee); lookup(unit_.scopes, n.call_scope, "call scope"); if (n.receiver) expr(*n.receiver); for (const auto& a : n.arguments) expr(a.expression); if (n.task_owner) lookup(unit_.scopes, *n.task_owner, "task owner"); },
      [&](const ast::ConstructExpr& n) { declaration(n.class_decl); function(n.constructor); for (const auto& a : n.arguments) expr(a.expression); },
      [&](const ast::FieldExpr& n) { expr(n.object); variable(n.field); },
      [&](const ast::IndexExpr& n) { expr(n.object); if (n.indices.empty()) fail("lowering_invalid_ast", "empty index list"); for (auto i : n.indices) expr(i); },
      [&](const ast::StringSliceExpr& n) { expr(n.string); expr(n.begin); expr(n.end); },
      [&](const ast::BlockExpr& n) { lookup(unit_.scopes, n.scope, "block scope"); for (auto id : n.statements) { statement(id); evaluation[index].push_back(unit_.expressions.size()+id.value-1); } if (n.tail) expr(*n.tail); },
      [&](const ast::IfExpr& n) { expr(n.condition); expr(n.then_block); if (n.else_branch) expr(*n.else_branch); },
      [&](const ast::MatchExpr& n) { expr(n.subject); for (const auto& arm : n.arms) { expr(arm.body); std::visit([&](const auto& p) { using T = std::decay_t<decltype(p)>; if constexpr(std::is_same_v<T, ast::ValuePattern>) expr(p.value); else expr(p.condition); }, arm.pattern); } if (n.else_block) expr(*n.else_block); },
      [&](const ast::AwaitExpr& n) { expr(n.task); },
      [&](const ast::ArrayLiteral& n) { for (auto id : n.elements) expr(id); },
      [&](const ast::IntLiteral&) { if(!builtin(e.info.type,ast::BuiltinKind::Int))fail("lowering_invalid_ast","integer literal type mismatch"); },
      [&](const ast::CharLiteral& n) { if(n.value>127||!builtin(e.info.type,ast::BuiltinKind::Char))fail("lowering_invalid_ast","invalid char literal"); },
      [&](const ast::BoolLiteral&) { if(!builtin(e.info.type,ast::BuiltinKind::Bool))fail("lowering_invalid_ast","bool literal type mismatch"); },
      [&](const ast::FloatLiteral&) { if(!builtin(e.info.type,ast::BuiltinKind::Float))fail("lowering_invalid_ast","float literal type mismatch"); },
      [&](const ast::StringLiteral&) { if(!builtin(e.info.type,ast::BuiltinKind::String))fail("lowering_invalid_ast","string literal type mismatch"); },
      [&](const auto&) {}
    }, e.payload);
  }
  for (const auto& s : unit_.statements) {
    validateNode(s.node);
    auto index = unit_.expressions.size()+static_cast<std::size_t>(&s-unit_.statements.data());
    auto evaluated = [&](ast::ExprId id) { expression(id); evaluation[index].push_back(id.value-1); };
    std::visit(Visit{
      [&](const ast::ExprStmt& n) { evaluated(n.expression); },
      [&](const ast::DeclStmt& n) { declaration(n.declaration); if(const auto* v=std::get_if<ast::VariableDecl>(&declaration(n.declaration).payload);v&&v->initializer)evaluated(*v->initializer); },
      [&](const ast::WhileStmt& n) { evaluated(n.condition); evaluated(n.body); },
      [&](const ast::ForRangeStmt& n) { variable(n.variable); evaluated(n.start); evaluated(n.stop); evaluated(n.step); evaluated(n.body); lookup(unit_.scopes, n.iteration_scope, "iteration scope"); },
      [&](const ast::ForEachStmt& n) { variable(n.variable); evaluated(n.iterable); evaluated(n.body); lookup(unit_.scopes, n.iteration_scope, "iteration scope"); },
      [&](const ast::ReturnStmt& n) { function(n.function); if (n.value) evaluated(*n.value); },
      [&](const ast::BreakStmt& n) { statement(n.loop); },
      [&](const ast::ContinueStmt& n) { statement(n.loop); },
      [&](const ast::YieldStmt& n) { function(n.function); evaluated(n.value); }
    }, s.payload);
  }
  auto acyclic = [&](const std::vector<std::vector<std::size_t>>& graph, const char* message) {
    std::vector<unsigned char> color(graph.size());
    for (std::size_t root=0;root<graph.size();++root) {
      if(color[root])continue;
      std::vector<std::pair<std::size_t,std::size_t>> stack{{root,0}};color[root]=1;
      while(!stack.empty()) {
        auto& frame=stack.back();
        if(frame.second==graph[frame.first].size()){color[frame.first]=2;stack.pop_back();continue;}
        auto next=graph[frame.first][frame.second++];
        if(color[next]==1)fail("lowering_invalid_ast",message);
        if(!color[next]){color[next]=1;stack.push_back({next,0});}
      }
    }
  };
  acyclic(evaluation,"AST evaluation graph contains a cycle");
  std::vector<std::vector<std::size_t>> borrow_graph(unit_.borrows.size());
  for(std::size_t i=0;i<unit_.borrows.size();++i)for(auto dependency:unit_.borrows[i].dependencies){lookup(unit_.borrows,dependency,"borrow dependency");borrow_graph[i].push_back(dependency.value-1);}
  acyclic(borrow_graph,"borrow dependency cycle");
  for (const auto& borrow : unit_.borrows) {
    if(static_cast<unsigned>(borrow.origin)>static_cast<unsigned>(ast::BorrowOriginKind::View)||static_cast<unsigned>(borrow.lifetime_check)>static_cast<unsigned>(ast::LifetimeCheck::RequiresRuntimeValidation))fail("lowering_invalid_ast","unknown borrow provenance");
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
  if (std::holds_alternative<ast::FixedArrayType>(semanticType(id)) || std::holds_alternative<ast::ArrayParameterType>(semanticType(id))) return "a";
  if (const auto* c = std::get_if<ast::ClassType>(&semanticType(id))) {
    const auto& d = declaration(c->declaration); const auto& m = lookup(unit_.modules, d.module, "class module");
    auto full = m.package_name + "::" + m.module_name + "::" + d.name;
    return "C" + std::to_string(full.size()) + full;
  }
  fail("lowering_invalid_ast", "task/stream types cannot appear in a function signature");
}
std::string Lowerer::symbol(ast::DeclId id) {
  const auto& d = declaration(id); const auto& f = function(id);
  auto override = options_.symbols.find(id.value);
  if (override != options_.symbols.end()) {
    if (override->second.empty()) fail("lowering_invalid_ast", "empty symbol override");
    return override->second;
  }
  if (f.linkage == ast::Linkage::ImportedNative) fail("lowering_runtime_abi", "native symbol mapping must be explicit");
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
  std::function<std::string(const Type&)> name = [&](const Type& t) {
    if (t.isVoid()) return std::string("void");
    if (t.isInteger()) return "i"+std::to_string(t.bits());
    if (t.kind()==TypeKind::Double) return std::string("double");
    if (t.kind()==TypeKind::Pointer) return std::string("ptr");
    std::string text="{";
    for(std::size_t i=0;i<t.elementCount();++i){if(i)text+=',';text+=name(t.elementType(i));}
    return text+'}';
  };
  std::string text = (function.returnZeroExtend()?"zeroext ":"")+name(function.returnType()) + "(";
  for (std::size_t i = 0; i < function.arguments().size(); ++i) { if (i) text += ','; text += name(function.argument(i).type())+(function.argument(i).zeroExtend()?" zeroext":""); }
  return text + ')';
}
void Lowerer::declareFunctions() {
  for (std::uint32_t i = 1; i <= unit_.declarations.size(); ++i) {
    const auto& d = unit_.declarations[i-1]; current_ = &d.node;
    const auto* f = std::get_if<ast::FunctionDecl>(&d.payload); if (!f || f->builtin != ast::BuiltinOperation::None) continue;
    const bool define = primary_.count(d.module.value) && f->linkage != ast::Linkage::ImportedNative && f->linkage != ast::Linkage::ImportedNova && (f->body.has_value() || (f->is_constructor && d.node.origin == ast::SourceOrigin::Synthesized));

    std::vector<const Type*> parameters;
    if (f->self_parameter) parameters.push_back(&context().pointerType());
    for (auto p : f->parameters) {
      const auto& v = variable(p);
      const bool address = v.binding != ast::BindingMode::Value ||
        (f->linkage == ast::Linkage::ImportedNative && type(v.type).isAggregate());
      parameters.push_back(address ? &context().pointerType() : &type(v.type));
    }

    const auto& result = f->execution != ast::ExecutionKind::Sync || (f->linkage == ast::Linkage::ImportedNative && type(f->result.type).isAggregate()) ? context().pointerType() : f->result.mode == ast::ResultMode::Value ? type(f->result.type) : context().pointerType();
    const auto function_symbol = symbol({i});
    for (const auto& existing : module().functions()) if(existing->name()==function_symbol) fail("lowering_pending", "symbol encoding collision; supply an explicit shared symbol mapping for overloaded array types: "+function_symbol);
    auto& ir_function = module().addFunction(function_symbol, result, parameters, !define,
      define && f->linkage == ast::Linkage::Internal ? ir::Linkage::Internal : ir::Linkage::External);
    if(result.isInteger()&&result.bits()<=8)ir_function.setReturnZeroExtend(true);
    for(const auto& parameter:ir_function.arguments())if(parameter->type().isInteger()&&parameter->type().bits()<=8)parameter->setZeroExtend(true);
    functions_[i] = &ir_function;
    if(!define)output_.imports.push_back({i,ir_function.name(),signature(ir_function)});
    if (define && f->linkage == ast::Linkage::Exported) output_.exports.push_back({i, ir_function.name(), signature(ir_function)});
  }
}
void Lowerer::local(ast::DeclId id) {
  const auto& d = declaration(id);
  if (std::holds_alternative<ast::TypeAliasDecl>(d.payload)) return;
  const auto& v = variable(id);
  if (v.storage != ast::Storage::Local || slots_.count(id.value)) fail("lowering_invalid_ast", "invalid or repeated local declaration");
  if (v.binding != ast::BindingMode::Value) {
    if (!v.initializer) fail("lowering_invalid_ast", "reference local lacks initializer");
    auto& address = requireValue(emit(*v.initializer));
    if (address.type().kind() != TypeKind::Pointer || expression(*v.initializer).info.category != ast::Category::Borrow)
      fail("lowering_invalid_ast", "reference initializer must produce a borrow address");
    slots_[id.value] = &address; return;
  }
  auto& address = slot(type(v.type)); slots_[id.value] = &address; initializeRootSlot(address, type(v.type), !stack_variables_.count(id.value));
  const auto& slot_type = type(v.type);
  if(!regions_.empty() && (slot_type.kind() == TypeKind::Pointer || slot_type.isAggregate() || borrowed_slots_.count(id.value)))
    (void)rt("region_bind",context().voidType(),{regions_.back(),&address});
  if (v.initializer) {
    if (!sameType(v.type, expression(*v.initializer).info.type) || expression(*v.initializer).info.category != ast::Category::Value)
      fail("lowering_invalid_ast", "initializer requires explicit conversion to the local value type");
    auto* initial = emit(*v.initializer);
    if (!block_->terminated()) mark(builder().store(requireValue(initial), address));
  }
}
void Lowerer::lowerFunction(ast::DeclId id) {
  if (function(id).execution != ast::ExecutionKind::Sync) { lowerAsync(id); return; }
  function_id_ = id.value; function_ = functions_.at(id.value); block_ = &function_->addBlock();
  function_managed_ = functionNeedsManaged(id);
  function_borrowing_ = functionNeedsBorrowing(id);
  borrow_handles_.clear();borrow_values_.clear();regions_.clear();all_regions_.clear();loop_region_depths_.clear();
  rootsEnter();
  if(function_borrowing_){auto& function_region=rt("region_enter",context().pointerType(),{&context().nullPointer()});regions_.push_back(&function_region);all_regions_[function(id).function_scope.value]=&function_region;}
  evaluated_.clear(); slots_.clear(); values_.clear(); loops_.clear(); scope_handles_.clear(); scope_stack_.clear();
  const auto& f = function(id);
  if (f.self_parameter) { auto& self = slot(context().pointerType()); builder().store(function_->argument(0), self); slots_[f.self_parameter->value] = &self; rootValue(function_->argument(0)); }
  for (std::size_t i = 0; i < f.parameters.size(); ++i) {
    const auto pid = f.parameters[i]; const auto& v = variable(pid);
    if (v.binding != ast::BindingMode::Value) {
      slots_[pid.value] = &function_->argument(i + (f.self_parameter ? 1 : 0));
      if (!raw_reference_params_.count(pid.value)) borrow_handles_.insert(slots_[pid.value]);
    }
    else {
      const auto& slot_type = type(v.type);
      if (slot_type.kind() != TypeKind::Pointer && !slot_type.isAggregate() &&
          !assigned_.count(pid.value) && !borrowed_slots_.count(pid.value)) {
        values_[pid.value] = &function_->argument(i + (f.self_parameter ? 1 : 0));
        continue;
      }
      auto& address = slot(type(v.type)); slots_[pid.value] = &address;
      if (f.linkage == ast::Linkage::ImportedNative && builtin(v.type, ast::BuiltinKind::String))
        builder().store(builder().load(stringType(), function_->argument(i + (f.self_parameter ? 1 : 0))), address);
      else builder().store(function_->argument(i + (f.self_parameter ? 1 : 0)), address);
      if(!regions_.empty() && (slot_type.kind() == TypeKind::Pointer || slot_type.isAggregate() || borrowed_slots_.count(pid.value)))
        (void)rt("region_bind",context().voidType(),{regions_.back(),&address});
    }
  }
  ctor_preamble_ = false;
  if (roots_) for (auto p : f.parameters) {
    if(variable(p).binding != ast::BindingMode::Value) {rootValue(*slots_.at(p.value));continue;}
    const auto& t = type(variable(p).type);
    if (t.kind() == TypeKind::Pointer || t.isAggregate()) {
      const auto kind = t.kind() == TypeKind::Pointer ? 1 : &t == &arrayType() ? 3 : 2;
      (void)rt("root_slot", context().voidType(), {roots_, slots_.at(p.value), &integer(32, kind)});
    }
  }
  if (f.body) (void)emit(*f.body);
  else if (f.is_constructor && declaration(id).owner_class) {
    auto owner = *declaration(id).owner_class;
    const auto& c = std::get<ast::ClassDecl>(declaration(owner).payload);
    if (c.base) {
      std::optional<ast::DeclId> base_constructor;
      for (auto member : std::get<ast::ClassDecl>(declaration(c.base->declaration).payload).members) {
        if (const auto* candidate = std::get_if<ast::FunctionDecl>(&declaration(member).payload); candidate && candidate->is_constructor && candidate->parameters.empty()) {
          if (base_constructor) fail("lowering_invalid_ast", "ambiguous implicit base constructor"); base_constructor = member;
        }
      }
      if (!base_constructor || !f.self_parameter) fail("lowering_invalid_ast", "implicit base constructor unavailable");
      auto& self = builder().load(context().pointerType(), *slots_.at(f.self_parameter->value)); builder().call(*functions_.at(base_constructor->value), {&self});
    }
    initializeFields(owner);
  } else fail("lowering_invalid_ast", "definition lacks a body");
  if (!block_->terminated()) {
    if (!function_->returnType().isVoid()) fail("lowering_invalid_ast", "non-void function has a reachable fallthrough");
    leaveRegions(0); rootsLeave(); builder().retVoid();
  }
  function_ = nullptr; block_ = nullptr; function_id_ = 0;
}
LoweredModule Lowerer::run() {
  validate();
  for (const auto& e : unit_.expressions) {
    const auto* bind = std::get_if<ast::BindReferenceExpr>(&e.payload);
    if (bind) {
      const auto& place = expression(bind->place);
      if (const auto* ref = std::get_if<ast::DeclRefExpr>(&place.payload))
        borrowed_slots_.insert(ref->declaration.value);
    }
    // A borrow fact on an ordinary value/place read only describes potential
    // provenance; a borrow cell is created only for Category::Borrow.
    if (e.info.category != ast::Category::Borrow || !e.info.borrow) continue;
    const auto& fact = lookup(unit_.borrows, *e.info.borrow, "borrow");
    if (fact.root_declaration) borrowed_slots_.insert(fact.root_declaration->value);
  }
  for (const auto& t : unit_.types) if (!std::holds_alternative<ast::BuiltinType>(t) || std::get<ast::BuiltinType>(t).kind == ast::BuiltinKind::String) managed_needed_ = true;
  for (const auto& e : unit_.expressions) if(e.info.category==ast::Category::Borrow||e.info.borrow)borrowing_needed_=true;
  for (const auto& d : unit_.declarations) if(const auto* v=std::get_if<ast::VariableDecl>(&d.payload);v&&v->binding!=ast::BindingMode::Value)borrowing_needed_=true;
  managed_needed_ |= borrowing_needed_;
  for (const auto& d : unit_.declarations) if (const auto* f = std::get_if<ast::FunctionDecl>(&d.payload); f && f->execution != ast::ExecutionKind::Sync) managed_needed_ = true;
  collectStackAllocations();
  collectRawReferences();
  for(std::uint32_t i=1;i<=unit_.declarations.size();++i)if(std::holds_alternative<ast::ClassDecl>(unit_.declarations[i-1].payload)) (void)classLayout({i});
  declareFunctions();
  // Global values are compile-time constants; evaluating mutable initializers at
  // module-load time would silently change Nova semantics.
  for (std::uint32_t i = 1; i <= unit_.declarations.size(); ++i) {
    const auto& d = unit_.declarations[i-1];
    const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
    if (v && (v->storage == ast::Storage::GlobalConstant || v->storage == ast::Storage::StaticField)) {
      current_ = &d.node;
      auto encode = [](const std::string& s) { return std::to_string(s.size()) + s; };
      const auto& m = lookup(unit_.modules, d.module, "global module");
      std::string name = "_NVG" + encode(m.package_name) + encode(m.module_name);
      if (d.owner_class) name += encode(declaration(*d.owner_class).name);
      name += encode(d.name);
      auto override = options_.symbols.find(i); if (override != options_.symbols.end()) name = override->second;
      if (!primary_.count(d.module.value)) {
        globals_[i] = &module().addExternalGlobal(name, type(v->type), v->storage == ast::Storage::GlobalConstant || v->binding_readonly);
        output_.imports.push_back({i,name,"global "+semanticName(v->type)});
        continue;
      }
      if (!v->initializer) fail("lowering_invalid_ast", "global/static initializer is missing");
      auto initial = evaluateConstant(*v->initializer);
      const auto linkage = d.visibility == ast::Visibility::Public ? ir::Linkage::External : ir::Linkage::Internal;
      const bool constant = v->storage == ast::Storage::GlobalConstant || v->binding_readonly;
      if (!sameType(v->type, initial.type)) fail("lowering_invalid_ast", "global initializer type mismatch");
      globals_[i] = &constantGlobal(name, v->type, initial, constant, linkage);
      if(linkage==ir::Linkage::External)output_.exports.push_back({i,name,"global "+semanticName(v->type)});
    }
  }
  // Keep a stable definition list: runtime/helper declaration insertion may grow
  // the module function vector while a body is being emitted.
  std::vector<ast::DeclId> definitions;
  for (const auto& item : functions_) if (!item.second->isDeclaration()) definitions.push_back({item.first});
  for (auto id : definitions) lowerFunction(id);
  for (const auto& item : classes_) {
    const auto& d=declaration({item.first});const auto& m=lookup(unit_.modules,d.module,"class module");
    ClassMetadata metadata{item.first, m.package_name+"::"+m.module_name+"::"+d.name, item.second.size, item.second.alignment, {}, {}};
    for (const auto& field : item.second.fields) metadata.fields.push_back({field.first,field.second,declaration({field.first}).name,semanticName(variable({field.first}).type)});
    for (std::size_t i=0;i<item.second.methods.size();++i) {
      auto id=item.second.methods[i]; metadata.methods.push_back({id,i,functions_.at(id)->name(),declaration({id}).name,signature(*functions_.at(id))});
    }
    output_.classes.push_back(std::move(metadata));
  }
  if(options_.emit_entrypoint) entrypoint();
  current_ = nullptr;
  if (options_.verify_lowering_output) {
    const auto diagnostics = ir::verify(module());
    if (!diagnostics.empty()) fail("lowering_invalid_ir", diagnostics.front().message);
  }
  return std::move(output_);
}

Value& Lowerer::stringCompare(Value& left, Value& right) {
  auto* saved_function = function_; auto* saved_block = block_; auto* saved_node = current_;
  if (!string_compare_) {
    string_compare_ = &module().addFunction("__nvc_string_compare", context().intType(32), {&stringType(), &stringType()}, false, ir::Linkage::Internal);
    function_ = string_compare_; block_ = &function_->addBlock(); current_ = nullptr;
    auto& lp = stringPart(function_->argument(0), 0); auto& ln = stringPart(function_->argument(0), 1);
    auto& rp = stringPart(function_->argument(1), 0); auto& rn = stringPart(function_->argument(1), 1);
    auto& index = slot(context().intType(64)); builder().store(integer(64, 0), index);
    auto& test = function_->addBlock(); auto& body = function_->addBlock(); auto& lengths = function_->addBlock();
    auto& different = function_->addBlock(); auto& next = function_->addBlock();
    builder().branch(test); block_ = &test;
    auto& i = builder().load(context().intType(64), index);
    auto& lin = builder().compare(Predicate::ULT, i, ln); auto& rin = builder().compare(Predicate::ULT, i, rn);
    auto& both = builder().binary(Opcode::And, lin, rin); builder().conditionalBranch(both, body, lengths);
    block_ = &body;
    auto& la = builder().pointerOffset(lp, context().intType(8), i); auto& ra = builder().pointerOffset(rp, context().intType(8), i);
    auto& l = builder().load(context().intType(8), la); auto& r = builder().load(context().intType(8), ra);
    auto& equal = builder().compare(Predicate::EQ, l, r); builder().conditionalBranch(equal, next, different);
    block_ = &different;
    auto& less = builder().compare(Predicate::ULT, l, r); auto& answer = builder().select(less, integer(32, -1), integer(32, 1)); builder().ret(answer);
    block_ = &next; auto& advanced = builder().add(i, integer(64, 1)); builder().store(advanced, index); builder().branch(test);
    block_ = &lengths;
    auto& same = builder().compare(Predicate::EQ, ln, rn); auto& shorter = builder().compare(Predicate::ULT, ln, rn);
    auto& order = builder().select(shorter, integer(32, -1), integer(32, 1)); auto& result = builder().select(same, integer(32, 0), order); builder().ret(result);
    function_ = saved_function; block_ = saved_block; current_ = saved_node;
  }
  return mark(builder().call(*string_compare_, {&left, &right}));
}
Value& Lowerer::compare(ast::BinaryOp op, Value& left, Value& right, ast::TypeId operand_type) {
  if (&left.type() != &right.type()) fail("lowering_invalid_ast", "comparison requires explicit common operand type");
  if (builtin(operand_type, ast::BuiltinKind::String)) {
    if (op != ast::BinaryOp::Equal && op != ast::BinaryOp::NotEqual)
      fail("lowering_invalid_ast", "string ordering is not a Nova operator");
    auto& order = stringCompare(left, right);
    return mark(builder().compare(op == ast::BinaryOp::Equal ? Predicate::EQ : Predicate::NE, order, integer(32, 0)));
  }
  if (&left.type() == &arrayType()) {
    if (op != ast::BinaryOp::Equal && op != ast::BinaryOp::NotEqual) fail("lowering_invalid_ast", "array only supports identity equality");
    auto& a = arrayPart(left, 0); auto& b = arrayPart(right, 0);
    return mark(builder().compare(op == ast::BinaryOp::Equal ? Predicate::EQ : Predicate::NE, a, b));
  }
  if (left.type().kind() == TypeKind::Double) {
    FloatPredicate predicate = FloatPredicate::OEQ;
    switch (op) {
    case ast::BinaryOp::Equal: predicate = FloatPredicate::OEQ; break;
    case ast::BinaryOp::NotEqual: predicate = FloatPredicate::UNE; break;
    case ast::BinaryOp::Less: predicate = FloatPredicate::OLT; break;
    case ast::BinaryOp::LessEqual: predicate = FloatPredicate::OLE; break;
    case ast::BinaryOp::Greater: predicate = FloatPredicate::OGT; break;
    case ast::BinaryOp::GreaterEqual: predicate = FloatPredicate::OGE; break;
    default: fail("lowering_invalid_ast", "invalid comparison operator");
    }
    return mark(builder().floatingCompare(predicate, left, right));
  }
  const bool unsigned_byte = builtin(operand_type, ast::BuiltinKind::Char);
  Predicate predicate = Predicate::EQ;
  switch (op) {
  case ast::BinaryOp::Equal: predicate = Predicate::EQ; break;
  case ast::BinaryOp::NotEqual: predicate = Predicate::NE; break;
  case ast::BinaryOp::Less: predicate = unsigned_byte ? Predicate::ULT : Predicate::SLT; break;
  case ast::BinaryOp::LessEqual: predicate = unsigned_byte ? Predicate::ULE : Predicate::SLE; break;
  case ast::BinaryOp::Greater: predicate = unsigned_byte ? Predicate::UGT : Predicate::SGT; break;
  case ast::BinaryOp::GreaterEqual: predicate = unsigned_byte ? Predicate::UGE : Predicate::SGE; break;
  default: fail("lowering_invalid_ast", "invalid comparison operator");
  }
  if (builtin(operand_type, ast::BuiltinKind::Bool) && predicate != Predicate::EQ && predicate != Predicate::NE)
    fail("lowering_invalid_ast", "bool only supports equality comparisons");
  return mark(builder().compare(predicate, left, right));
}
Value* Lowerer::emit(ast::ExprId id) {
  const auto& e = expression(id); auto* previous = current_; current_ = &e.node;
  if (active_expr_.size() + active_stmt_.size() > 512) fail("lowering_capacity", "AST nesting exceeds the supported depth of 512");
  if (!active_expr_.insert(id.value).second) fail("lowering_invalid_ast", "expression evaluation cycle");

  auto* result = emitPayload(e, id);
  if (!block_->terminated()) {
    if (e.info.category == ast::Category::Void) {
      if (!builtin(e.info.type, ast::BuiltinKind::Void) || result) fail("lowering_invalid_ast", "invalid void expression result");
    } else {
      if (!result) fail("lowering_invalid_ast", "non-void expression produced no value");
      const auto& expected = e.info.category == ast::Category::Value ? type(e.info.type) : context().pointerType();
      if (&result->type() != &expected) fail("lowering_invalid_ast", "expression result type/category mismatch");
    }
    if (e.info.completion == ast::Completion::NoNormalCompletion) fail("lowering_invalid_ast", "NoNormalCompletion expression unexpectedly falls through");
  }
  if (result && !block_->terminated()) {
    if (e.info.category == ast::Category::Borrow && !borrow_handles_.count(result) &&
        (!raw_borrow_id_ || *raw_borrow_id_ != id.value)) result = &makeBorrow(*result,e);
    rootValue(*result); evaluated_[id.value] = result;
    if (e.info.borrow) borrow_values_[e.info.borrow->value] = result;
  }
  active_expr_.erase(id.value); current_ = previous; return result;
}
Value* Lowerer::emitPayload(const ast::Expr& e, ast::ExprId id) {
  return std::visit(Visit{
    [&](const ast::BoolLiteral& n) -> Value* { if (!builtin(e.info.type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "bool literal type mismatch"); return &integer(1, n.value); },
    [&](const ast::CharLiteral& n) -> Value* { if (n.value > 127 || !builtin(e.info.type, ast::BuiltinKind::Char)) fail("lowering_invalid_ast", "source char literal must be ASCII"); return &integer(8, n.value); },
    [&](const ast::IntLiteral& n) -> Value* { if (!builtin(e.info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "integer literal type mismatch"); return &integer(32, n.value); },
    [&](const ast::FloatLiteral& n) -> Value* { if (!builtin(e.info.type, ast::BuiltinKind::Float)) fail("lowering_invalid_ast", "float literal type mismatch"); return &context().floating(n.binary64_bits); },
    [&](const ast::StringLiteral& n) -> Value* { if (!builtin(e.info.type, ast::BuiltinKind::String) || n.utf8_bytes.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) fail("lowering_invalid_ast", "invalid string literal type or length"); return &stringLiteral(n.utf8_bytes); },
    [&](const ast::NoneLiteral&) -> Value* { if (e.info.category != ast::Category::Void) fail("lowering_invalid_ast", "none must have void category"); return nullptr; },
    [&](const ast::DeclRefExpr& n) -> Value* {
      const auto& v = variable(n.declaration);
      if (e.info.category != ast::Category::Place || !sameType(v.type, e.info.type)) fail("lowering_invalid_ast", "variable reference must be a place of its declared type");
      if (e.info.access.may_write_place && ((v.binding == ast::BindingMode::Value && v.binding_readonly) || v.binding == ast::BindingMode::ReadOnlyAlias || v.binding == ast::BindingMode::CallReadOnlyAlias)) fail("lowering_invalid_ast", "readonly variable advertised as writable");
      auto found = slots_.find(n.declaration.value);
      if (found != slots_.end()) return v.binding == ast::BindingMode::Value || raw_reference_params_.count(n.declaration.value) ? found->second : &borrowAddress(*found->second);
      auto global = globals_.find(n.declaration.value); if (global != globals_.end()) {
        noteAbiUse(n.declaration,"storage-access"); return global->second;
      }
      // A resolved, unqualified instance field uses this method's explicit self.
      // Field identity and layout are already known; no name lookup is repeated.
      if (v.storage == ast::Storage::InstanceField) {
        const auto& method = function({function_id_});
        const auto& owner = declaration({function_id_}).owner_class;
        if (!method.self_parameter || !owner) fail("lowering_invalid_ast", "instance field requires an enclosing receiver");
        noteAbiUse(*owner,"field-access",declaration(n.declaration).name);
        auto& layout = classLayout(*owner);
        auto field = layout.fields.find(n.declaration.value);
        auto self = slots_.find(method.self_parameter->value);
        if (field == layout.fields.end() || self == slots_.end()) fail("lowering_invalid_ast", "field does not belong to the enclosing receiver");
        auto& object = builder().load(context().pointerType(), *self->second);
        return &offset(object, field->second);
      }
      fail("lowering_invalid_ast", "variable used before its declaration or outside this function");
    },
    [&](const ast::ReadExpr& n) -> Value* {
      const auto& source = expression(n.place);
      if ((source.info.category != ast::Category::Place && source.info.category != ast::Category::Borrow) || !source.info.access.may_read || !sameType(source.info.type, e.info.type)) fail("lowering_invalid_ast", "Read requires a readable place/borrow of the same type");
      if (const auto* ref = std::get_if<ast::DeclRefExpr>(&source.payload)) {
        auto found = values_.find(ref->declaration.value);
        if (found != values_.end()) return found->second;
      }
      auto* address = emit(n.place); if (block_->terminated()) return nullptr;
      if (source.info.category == ast::Category::Borrow) address = &borrowAddress(requireValue(address));
      return &mark(builder().load(type(e.info.type), requireValue(address)));
    },
    [&](const ast::BindReferenceExpr& n) -> Value* {
      const auto& source = expression(n.place);
      if ((source.info.category != ast::Category::Place && source.info.category != ast::Category::Borrow) || n.mode == ast::BindingMode::Value ||
          (n.mode == ast::BindingMode::MutableAlias && !source.info.access.may_write_place) || !sameType(source.info.type, e.info.type)) fail("lowering_invalid_ast", "invalid reference binding");
      return emit(n.place);
    },
    [&](const ast::MaterializeTemporaryExpr& n) -> Value* {
      auto* value = emit(n.value); if (block_->terminated()) return nullptr;
      if (expression(n.value).info.category != ast::Category::Value || !sameType(expression(n.value).info.type, e.info.type)) fail("lowering_invalid_ast", "invalid temporary materialization");
      auto& address = slot(type(e.info.type)); mark(builder().store(requireValue(value), address)); return &address;
    },
    [&](const ast::UnaryExpr& n) -> Value* {
      auto* input = emit(n.operand); if (block_->terminated()) return nullptr; auto& value = requireValue(input);
      if (n.op == ast::UnaryOp::Not) {
        if (!builtin(expression(n.operand).info.type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "not requires bool");
        return &mark(builder().binary(Opcode::Xor, value, integer(1, 1)));
      }
      if (!sameType(expression(n.operand).info.type, e.info.type) ||
          (!builtin(e.info.type, ast::BuiltinKind::Int) && !builtin(e.info.type, ast::BuiltinKind::Float))) fail("lowering_invalid_ast", "unary numeric operator requires int or float");
      if (n.op == ast::UnaryOp::Plus) return &value;
      if (builtin(e.info.type, ast::BuiltinKind::Float)) return &mark(builder().floatingNegate(value));
      return &checkedInteger(ast::BinaryOp::Subtract, integer(32, 0), value);
    },
    [&](const ast::BinaryExpr& n) -> Value* {
      auto* left = emit(n.left); if (block_->terminated()) return nullptr;
      const auto& operand_type = expression(n.left).info.type;
      if (!sameType(operand_type, expression(n.right).info.type)) fail("lowering_invalid_ast", "binary operands require explicit common type");
      if (n.op == ast::BinaryOp::And || n.op == ast::BinaryOp::Or) {
        if (!builtin(operand_type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "short-circuit operands must be bool");
        auto* entry = block_; auto& rhs = function_->addBlock(); auto& merge = function_->addBlock();
        if (n.op == ast::BinaryOp::And) mark(builder().conditionalBranch(requireValue(left), rhs, merge));
        else mark(builder().conditionalBranch(requireValue(left), merge, rhs));
        block_ = &rhs; auto* right = emit(n.right); auto* rhs_end = block_; const bool reaches = !block_->terminated();
        if (reaches) builder().branch(merge);
        block_ = &merge; auto& phi = builder().phi(context().intType(1));
        phi.addIncoming(integer(1, n.op == ast::BinaryOp::Or), *entry);
        if (reaches) phi.addIncoming(requireValue(right), *rhs_end);
        return &mark(phi);
      }
      auto* right = emit(n.right); if (block_->terminated()) return nullptr;
      auto& a = requireValue(left); auto& b = requireValue(right);
      if (n.op == ast::BinaryOp::Xor) {
        if (!builtin(operand_type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "xor operands must be bool");
        return &mark(builder().binary(Opcode::Xor, a, b));
      }
      if (n.op >= ast::BinaryOp::Less && n.op <= ast::BinaryOp::NotEqual) return &compare(n.op, a, b, operand_type);
      if (builtin(operand_type, ast::BuiltinKind::Int)) return &checkedInteger(n.op, a, b);
      if (!builtin(operand_type, ast::BuiltinKind::Float) || n.op == ast::BinaryOp::Remainder) fail("lowering_invalid_ast", "invalid numeric operand types");
      auto op = n.op == ast::BinaryOp::Add ? Opcode::FAdd : n.op == ast::BinaryOp::Subtract ? Opcode::FSub : n.op == ast::BinaryOp::Multiply ? Opcode::FMul : Opcode::FDiv;
      return &mark(builder().binary(op, a, b));
    },
    [&](const ast::ConvertExpr& n) -> Value* {
      auto* input = emit(n.operand); if (block_->terminated()) return nullptr; auto& value = requireValue(input);
      auto source_type = expression(n.operand).info.type;
      switch (n.kind) {
      case ast::ConversionKind::CharToInt:
        if (!builtin(source_type, ast::BuiltinKind::Char) || !builtin(e.info.type, ast::BuiltinKind::Int)) break;
        return &mark(builder().cast(Opcode::ZExt, value, context().intType(32)));
      case ast::ConversionKind::IntToFloat:
        if (!builtin(source_type, ast::BuiltinKind::Int) || !builtin(e.info.type, ast::BuiltinKind::Float)) break;
        return &mark(builder().cast(Opcode::SIToFP, value, context().doubleType()));
      case ast::ConversionKind::IntToChar: {
        if (!builtin(source_type, ast::BuiltinKind::Int) || !builtin(e.info.type, ast::BuiltinKind::Char)) break;
        auto& invalid = builder().compare(Predicate::UGT, value, integer(32, 255));
        guard(invalid, "NOVA-R-CONVERSION", options_.runtime.conversion_code);
        return &mark(builder().cast(Opcode::Trunc, value, context().intType(8)));
      }
      case ast::ConversionKind::FloatToInt: {
        if (!builtin(source_type, ast::BuiltinKind::Float) || !builtin(e.info.type, ast::BuiltinKind::Int)) break;
        // fptosi is defined only after truncation fits; ordered checks reject NaN.
        auto& above = builder().floatingCompare(FloatPredicate::OGT, value, floating(-2147483649.0));
        auto& below = builder().floatingCompare(FloatPredicate::OLT, value, floating(2147483648.0));
        auto& valid = builder().binary(Opcode::And, above, below);
        auto& invalid = builder().binary(Opcode::Xor, valid, integer(1, 1));
        guard(invalid, "NOVA-R-CONVERSION", options_.runtime.conversion_code);
        return &mark(builder().cast(Opcode::FPToSI, value, context().intType(32)));
      }
      case ast::ConversionKind::DerivedToBase: {
        const auto* from = std::get_if<ast::ClassType>(&semanticType(source_type));
        const auto* to = std::get_if<ast::ClassType>(&semanticType(e.info.type));
        if (!from || !to || n.origin != ast::ConversionOrigin::Implicit) break;
        auto id = from->declaration;
        std::set<std::uint32_t> seen;
        while (id.value != to->declaration.value) {
          if (!seen.insert(id.value).second) fail("lowering_invalid_ast", "class base cycle");
          const auto* c = std::get_if<ast::ClassDecl>(&declaration(id).payload);
          if (!c || !c->base) fail("lowering_invalid_ast", "invalid derived-to-base conversion");
          id = c->base->declaration;
        }
        return &value;
      }
      }
      fail("lowering_invalid_ast", "conversion kind/type mismatch");
    },
    [&](const ast::AssignExpr& n) -> Value* {
      const auto& target = expression(n.target);
      if (!target.info.access.may_write_place || (target.info.category != ast::Category::Place && target.info.category != ast::Category::Borrow) ||
          expression(n.value).info.category != ast::Category::Value || !sameType(target.info.type, expression(n.value).info.type)) fail("lowering_invalid_ast", "assignment requires writable target and converted value");
      auto* address = emit(n.target); if (block_->terminated()) return nullptr;
      if(target.info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address));
      auto* value = emit(n.value);
      if (!block_->terminated() && std::holds_alternative<ast::StreamType>(semanticType(target.info.type))) {
        auto& old = builder().load(context().pointerType(), requireValue(address));
        auto& ready = rt("stream_abandon", context().intType(1), {&old, frame_}); suspendOn(ready);
      }
      if (!block_->terminated()) mark(builder().store(requireValue(value), requireValue(address)));
      return nullptr;
    },
    [&](const ast::MultiAssignExpr& n) -> Value* {
      std::vector<Value*> addresses, values;
      for (std::size_t i = 0; i < n.targets.size(); ++i) {
        const auto& target = expression(n.targets[i]);
        if (!target.info.access.may_write_place || !sameType(target.info.type, expression(n.values[i]).info.type) || expression(n.values[i]).info.category != ast::Category::Value) fail("lowering_invalid_ast", "invalid multi-assignment binding");
        auto* address=emit(n.targets[i]); if (block_->terminated()) return nullptr;
        if(target.info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address)); addresses.push_back(address);
      }
      for (auto id : n.values) { values.push_back(emit(id)); if (block_->terminated()) return nullptr; }
      for (std::size_t i = 0; i < addresses.size(); ++i) {
        if(std::holds_alternative<ast::StreamType>(semanticType(expression(n.targets[i]).info.type))) {
          auto& old=builder().load(context().pointerType(),requireValue(addresses[i]));auto& ready=rt("stream_abandon",context().intType(1),{&old,frame_});suspendOn(ready);
        }
        mark(builder().store(requireValue(values[i]),requireValue(addresses[i])));
      }
      return nullptr;
    },
    [&](const ast::CallExpr& n) -> Value* { return lowerCall(n); },
    [&](const ast::IndexExpr& n) -> Value* {
      if (!builtin(expression(n.object).info.type, ast::BuiltinKind::String)) return arrayIndex(n);
      if (n.indices.size() != 1 || e.info.access.may_write_place)
        fail("lowering_runtime_abi", "array shape/element layout ABI is not selected, or invalid string index");
      auto* object = emit(n.object); if (block_->terminated()) return nullptr;
      Value* string = object;
      if (expression(n.object).info.category != ast::Category::Value) { auto* address=object; if(expression(n.object).info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address)); string=&builder().load(stringType(),requireValue(address)); }
      auto& data = stringPart(requireValue(string), 0); auto& length = stringPart(requireValue(string), 1);
      auto* index = emit(n.indices[0]); if (block_->terminated()) return nullptr;
      if (!builtin(expression(n.indices[0]).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "string index must be int");
      auto& wide = builder().cast(Opcode::SExt, requireValue(index), context().intType(64));
      auto& bad = builder().compare(Predicate::UGE, wide, length); guard(bad, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
      return &mark(builder().pointerOffset(data, context().intType(8), wide));
    },
    [&](const ast::StringSliceExpr& n) -> Value* {
      if (!builtin(expression(n.string).info.type, ast::BuiltinKind::String) || e.info.category != ast::Category::Borrow || e.info.access.may_write_place)
        fail("lowering_invalid_ast", "string slice requires readonly borrowed string");
      auto* object = emit(n.string); if (block_->terminated()) return nullptr;
      Value* string = object;
      if (expression(n.string).info.category != ast::Category::Value) { auto* address=object; if(expression(n.string).info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address)); string=&builder().load(stringType(),requireValue(address)); }
      auto& data = stringPart(requireValue(string), 0); auto& length = stringPart(requireValue(string), 1);
      auto* begin = emit(n.begin); if (block_->terminated()) return nullptr;
      auto* end = emit(n.end); if (block_->terminated()) return nullptr;
      if (!builtin(expression(n.begin).info.type, ast::BuiltinKind::Int) || !builtin(expression(n.end).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "slice bounds must be int");
      auto& a = builder().cast(Opcode::SExt, requireValue(begin), context().intType(64));
      auto& b = builder().cast(Opcode::SExt, requireValue(end), context().intType(64));
      auto& reversed = builder().compare(Predicate::UGT, a, b); auto& outside = builder().compare(Predicate::UGT, b, length);
      auto& bad = builder().binary(Opcode::Or, reversed, outside); guard(bad, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
      auto& pointer = builder().pointerOffset(data, context().intType(8), a); auto& count = builder().sub(b, a);
      auto& view = assembleString(pointer, count); auto& address = slot(stringType()); builder().store(view, address); return &address;
    },
    [&](const ast::BlockExpr& n) -> Value* { return lowerBlock(n); },
    [&](const ast::IfExpr& n) -> Value* { return lowerIf(n, e.info); },
    [&](const ast::MatchExpr& n) -> Value* { return lowerMatch(n, e.info); },
    [&](const ast::ConstructExpr& n) -> Value* { return construct(n, id); },
    [&](const ast::FieldExpr& n) -> Value* {
      auto& object = objectValue(n.object);
      const auto& field = declaration(n.field); if (!field.owner_class) fail("lowering_invalid_ast", "field has no owning class");
      noteAbiUse(*field.owner_class,"field-access",field.name);
      auto& layout = classLayout(*field.owner_class); auto found = layout.fields.find(n.field.value);
      if (found == layout.fields.end()) fail("lowering_invalid_ast", "instance field missing from class layout");
      return &offset(object, found->second);
    },
    [&](const ast::ArrayLiteral& n) -> Value* { return arrayLiteral(n, e.info.type, id); },
    [&](const ast::AwaitExpr& n) -> Value* { return awaitTask(n, e.info.type); }
  }, e.payload);
}

Value* Lowerer::lowerBlock(const ast::BlockExpr& block) {
  const auto depth = scope_stack_.size();
  const auto region_depth=regions_.size();
  Value* parent=regions_.empty()?static_cast<Value*>(&context().nullPointer()):regions_.back();
  if(function_borrowing_){auto& region=rt("region_enter",context().pointerType(),{parent});regions_.push_back(&region);all_regions_[block.scope.value]=&region;}
  if(function_borrowing_){auto iteration=iteration_slots_.find(block.scope.value);if(iteration!=iteration_slots_.end())(void)rt("region_bind",context().voidType(),{regions_.back(),iteration->second});}
  if (async_) {
    auto& task = readAt(*frame_, 8, context().pointerType());
    auto& scope = rt("scope_enter", context().pointerType(), {&task});
    scope_handles_[block.scope.value] = &scope; scope_stack_.push_back({block.scope.value, &scope});
  }
  std::size_t begin = 0;
  const auto& f = function({function_id_});
  if (f.is_constructor && !ctor_preamble_) {
    ctor_preamble_ = true;
    const auto& d = declaration({function_id_}); if (!d.owner_class) fail("lowering_invalid_ast", "constructor has no owner class");
    const auto& c = std::get<ast::ClassDecl>(declaration(*d.owner_class).payload);
    if (c.base) {
      if (block.statements.empty()) fail("lowering_invalid_ast", "derived constructor missing initial super call");
      const auto* statement_node = std::get_if<ast::ExprStmt>(&statement(block.statements.front()).payload);
      const auto* call = statement_node ? std::get_if<ast::CallExpr>(&expression(statement_node->expression).payload) : nullptr;
      if (!call || call->dispatch != ast::DispatchKind::Super || !function(call->callee).is_constructor || !declaration(call->callee).owner_class || declaration(call->callee).owner_class->value != c.base->declaration.value) fail("lowering_invalid_ast", "derived constructor must start with its direct base constructor");
      emit(block.statements.front()); begin = 1;
    }
    if (!block_->terminated()) initializeFields(*d.owner_class);
  }
  for (std::size_t i = begin; i < block.statements.size(); ++i) { if (block_->terminated()) break; emit(block.statements[i]); }
  Value* tail = !block_->terminated() && block.tail ? emit(*block.tail) : nullptr;
  if (!block_->terminated()) exitScopes(depth);
  if(!block_->terminated())leaveRegions(region_depth);
  regions_.resize(region_depth);scope_stack_.resize(depth); return tail;
}
Value* Lowerer::lowerIf(const ast::IfExpr& n, const ast::ExprInfo& info) {
  if (!builtin(expression(n.condition).info.type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "if condition must be bool");
  if (!std::holds_alternative<ast::BlockExpr>(expression(n.then_block).payload)) fail("lowering_invalid_ast", "if then branch must be a block");
  const bool value = info.category != ast::Category::Void;
  if (value && !n.else_branch) fail("lowering_invalid_ast", "value if requires else");
  auto* condition = emit(n.condition); if (block_->terminated()) return nullptr;
  auto& yes = function_->addBlock(); auto& no = function_->addBlock(); auto& merge = function_->addBlock();
  mark(builder().conditionalBranch(requireValue(condition), yes, no));
  std::vector<std::pair<Value*, BasicBlock*>> incoming;
  block_ = &yes; auto* y = emit(n.then_block);
  if (!block_->terminated()) {
    if (value && (!sameType(info.type, expression(n.then_block).info.type) || info.category != expression(n.then_block).info.category)) fail("lowering_invalid_ast", "if branch type/category mismatch");
    incoming.push_back({y, block_}); builder().branch(merge);
  }
  block_ = &no; auto* z = n.else_branch ? emit(*n.else_branch) : nullptr;
  if (!block_->terminated()) {
    if (value && (!sameType(info.type, expression(*n.else_branch).info.type) || info.category != expression(*n.else_branch).info.category)) fail("lowering_invalid_ast", "else branch type/category mismatch");
    incoming.push_back({z, block_}); builder().branch(merge);
  }
  block_ = &merge;
  if (incoming.empty()) { builder().unreachable(); return nullptr; }
  if (!value) return nullptr;
  auto& phi = builder().phi(info.category == ast::Category::Value ? type(info.type) : context().pointerType());
  for (auto edge : incoming) phi.addIncoming(requireValue(edge.first), *edge.second);
  if(info.category==ast::Category::Borrow)borrow_handles_.insert(&phi);
  return &mark(phi);
}
Value* Lowerer::lowerMatch(const ast::MatchExpr& n, const ast::ExprInfo& info) {
  auto* subject = emit(n.subject); if (block_->terminated()) return nullptr;
  bool value = info.category != ast::Category::Void;
  if (value && !n.else_block) fail("lowering_invalid_ast", "value match requires else");
  auto& merge = function_->addBlock(); std::vector<std::pair<Value*, BasicBlock*>> incoming;
  std::optional<bool> predicate_mode;
  for (const auto& arm : n.arms) {
    bool predicate = std::holds_alternative<ast::PredicatePattern>(arm.pattern);
    if (predicate_mode && *predicate_mode != predicate) fail("lowering_invalid_ast", "match mixes predicate/value patterns");
    predicate_mode = predicate;
    Value* matches = nullptr;
    if (predicate) {
      auto id = std::get<ast::PredicatePattern>(arm.pattern).condition;
      if (!builtin(expression(id).info.type, ast::BuiltinKind::Bool)) fail("lowering_invalid_ast", "predicate pattern must be bool");
      matches = emit(id);
    } else {
      auto id = std::get<ast::ValuePattern>(arm.pattern).value;
      if (!sameType(expression(n.subject).info.type, expression(id).info.type)) fail("lowering_invalid_ast", "match pattern type mismatch");
      auto* candidate = emit(id);
      if (!block_->terminated()) matches = &compare(ast::BinaryOp::Equal, requireValue(subject), requireValue(candidate), expression(id).info.type);
    }
    if (block_->terminated()) break;
    auto& selected = function_->addBlock(); auto& next = function_->addBlock(); builder().conditionalBranch(requireValue(matches), selected, next);
    block_ = &selected; auto* result = emit(arm.body);
    if (!block_->terminated()) {
      if (value && (!sameType(info.type, expression(arm.body).info.type) || info.category != expression(arm.body).info.category)) fail("lowering_invalid_ast", "match arm type/category mismatch");
      incoming.push_back({result, block_}); builder().branch(merge);
    }
    block_ = &next;
  }
  if (!block_->terminated()) {
    auto* fallback = n.else_block ? emit(*n.else_block) : nullptr;
    if (!block_->terminated()) {
      if (value && (!sameType(info.type, expression(*n.else_block).info.type) || info.category != expression(*n.else_block).info.category)) fail("lowering_invalid_ast", "match else type/category mismatch");
      incoming.push_back({fallback, block_}); builder().branch(merge);
    }
  }
  block_ = &merge;
  if (incoming.empty()) { builder().unreachable(); return nullptr; }
  if (!value) return nullptr;
  auto& phi = builder().phi(info.category == ast::Category::Value ? type(info.type) : context().pointerType());
  for (auto edge : incoming) phi.addIncoming(requireValue(edge.first), *edge.second);
  if(info.category==ast::Category::Borrow)borrow_handles_.insert(&phi);
  return &mark(phi);
}
Value* Lowerer::lowerBuiltin(const ast::CallExpr& n) {
  const auto& f = function(n.callee);
  if (f.builtin == ast::BuiltinOperation::ProcessExit) {
    if (n.arguments.size() != 1 || !builtin(expression(n.arguments[0].expression).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "exit requires one int");
    auto* value = emit(n.arguments[0].expression); if (block_->terminated()) return nullptr;
    auto& status = builder().binary(Opcode::And, requireValue(value), integer(32, 255));
    auto& target = runtime(options_.runtime.exit_symbol, context().voidType(), {&context().intType(32)}, "void(i32)", "terminate immediately without scope waits or cleanup");
    mark(builder().call(target, {&status})); builder().unreachable(); return nullptr;
  }
  if (f.builtin == ast::BuiltinOperation::StringLength) {
    ast::ExprId id{};
    if (n.receiver) id = *n.receiver;
    else if (n.arguments.size() == 1) id = n.arguments[0].expression;
    else fail("lowering_invalid_ast", "length requires exactly one string receiver");
    if (!builtin(expression(id).info.type, ast::BuiltinKind::String)) fail("lowering_invalid_ast", "string length operand type mismatch");
    auto* string = emit(id); if (block_->terminated()) return nullptr;
    if (expression(id).info.category != ast::Category::Value) { auto* address=string; if(expression(id).info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address)); string=&builder().load(stringType(),requireValue(address)); }
    auto& length = stringPart(requireValue(string), 1); return &mark(builder().cast(Opcode::Trunc, length, context().intType(32)));
  }
  if (f.builtin == ast::BuiltinOperation::ArrayLength) {
    ast::ExprId id{};
    if (n.receiver) id = *n.receiver; else if (n.arguments.size() == 1) id = n.arguments.front().expression;
    else fail("lowering_invalid_ast", "array length requires one receiver");
    const auto& semantic = semanticType(expression(id).info.type);
    if (!std::holds_alternative<ast::FixedArrayType>(semantic) && !std::holds_alternative<ast::ArrayParameterType>(semantic)) fail("lowering_invalid_ast", "array length receiver type mismatch");
    auto* value = emit(id); if (block_->terminated()) return nullptr;
    if (expression(id).info.category != ast::Category::Value) { auto* address=value; if(expression(id).info.category==ast::Category::Borrow)address=&borrowAddress(requireValue(address)); value=&builder().load(arrayType(),requireValue(address)); }
    auto& shape = arrayPart(requireValue(value), 1); auto& length = shapeValue(shape, 1);
    return &mark(builder().cast(Opcode::Trunc, length, context().intType(32)));
  }
  if (f.builtin == ast::BuiltinOperation::Input) {
    if(n.receiver || n.arguments.empty())fail("lowering_invalid_ast","input requires mutable outputs and no receiver");
    std::vector<std::pair<Value*,unsigned>> outputs;
    for(const auto& argument:n.arguments) {
      if(argument.binding!=ast::BindingMode::MutableAlias || argument.effect!=ast::ParameterEffectKind::InitializeOnNormalReturn)fail("lowering_invalid_ast","input requires explicit InitializeOnNormalReturn mutable outputs");
      auto id=argument.expression;const auto& source=expression(id);
      if(source.info.category!=ast::Category::Borrow || !source.info.access.may_write_place)fail("lowering_invalid_ast","input output must be writable borrow");
      auto* address=emit(id);if(block_->terminated())return nullptr;
      const auto* primitive=std::get_if<ast::BuiltinType>(&semanticType(source.info.type));
      if(!primitive || primitive->kind==ast::BuiltinKind::Void)fail("lowering_invalid_ast","invalid input output type");
      outputs.push_back({&borrowAddress(requireValue(address)),static_cast<unsigned>(primitive->kind)});
    }
    for(const auto& output:outputs)(void)rt("input",context().voidType(),{&integer(32,output.second),output.first});
    return nullptr;
  }
  if (f.builtin == ast::BuiltinOperation::Print || f.builtin == ast::BuiltinOperation::Println || f.builtin == ast::BuiltinOperation::Format) {
    struct Argument { Value* value; ast::TypeId type; ast::Category category; };
    std::vector<Argument> arguments;
    auto append = [&](ast::ExprId id) {
      auto* value = emit(id); if (!block_->terminated()) arguments.push_back({&requireValue(value), expression(id).info.type, expression(id).info.category});
    };
    // Every source argument is evaluated once, left-to-right, before formatting.
    if (n.receiver) append(*n.receiver);
    for (const auto& argument : n.arguments) { if (block_->terminated()) return nullptr; append(argument.expression); }
    if (block_->terminated()) return nullptr;
    auto& packed = slot(context().arrayType(context().intType(8), std::max<std::size_t>(1, arguments.size()*24)));
    Value* output = nullptr;
    const bool format_output = n.receiver ? n.receiver_effect == ast::ParameterEffectKind::InitializeOnNormalReturn : !n.arguments.empty() && n.arguments[0].effect == ast::ParameterEffectKind::InitializeOnNormalReturn;
    if (f.builtin == ast::BuiltinOperation::Format && format_output) {
      if(arguments.empty() || (arguments[0].category != ast::Category::Borrow && arguments[0].category != ast::Category::Place))fail("lowering_invalid_ast","format output requires an explicit mutable place or borrow");
      const auto output_id=n.receiver?*n.receiver:n.arguments[0].expression;
      if(!expression(output_id).info.access.may_write_place)fail("lowering_invalid_ast","format output is readonly");
      if (!builtin(arguments[0].type, ast::BuiltinKind::String)) fail("lowering_invalid_ast", "format output must be string");
      output = arguments[0].category==ast::Category::Borrow?&borrowAddress(*arguments[0].value):arguments[0].value; arguments.erase(arguments.begin());
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
      auto argument = arguments[i]; auto& semantic = semanticType(argument.type);
      if (argument.category != ast::Category::Value) {if(argument.category==ast::Category::Borrow)argument.value=&borrowAddress(*argument.value);argument.value=&builder().load(type(argument.type),*argument.value);}
      unsigned tag = 0;
      if (const auto* primitive = std::get_if<ast::BuiltinType>(&semantic)) tag = static_cast<unsigned>(primitive->kind);
      else if (std::holds_alternative<ast::ClassType>(semantic)) {
        auto& table = readAt(*argument.value, 0, context().pointerType()); auto& hook = readAt(table, 16, context().pointerType());
        auto& available = builder().compare(Predicate::NE, hook, context().nullPointer());
        auto& invoke = function_->addBlock(); auto& fallback = function_->addBlock(); auto& merge = function_->addBlock(); builder().conditionalBranch(available, invoke, fallback);
        block_ = &invoke; auto& converted = builder().indirectCall(hook, stringType(), {&context().pointerType()}, {argument.value}); rootValue(converted);
        auto* invoke_end = block_; builder().branch(merge);
        block_ = &fallback; auto& class_name = readAt(table, 0, stringType()); builder().branch(merge);
        block_ = &merge; auto& result = builder().phi(stringType()); result.addIncoming(converted, *invoke_end); result.addIncoming(class_name, fallback);
        argument.value = &result; tag = static_cast<unsigned>(ast::BuiltinKind::String);
      } else fail("lowering_invalid_ast", "format argument is not a supported builtin or class value");
      if (tag == static_cast<unsigned>(ast::BuiltinKind::Void)) fail("lowering_invalid_ast", "void formatting argument");
      writeAt(packed, i*24, integer(32, tag)); writeAt(packed, i*24+4, integer(32, 0)); writeAt(packed, i*24+8, *argument.value);
    }
    if (f.builtin == ast::BuiltinOperation::Format) {
      auto& result = rt("format", stringType(), {&packed, &integer(32, static_cast<std::int64_t>(arguments.size()))}); rootValue(result);
      if (output) { mark(builder().store(result, *output)); return nullptr; }
      return &result;
    }
    (void)rt("write", context().voidType(), {&packed, &integer(32, static_cast<std::int64_t>(arguments.size())), &integer(32, f.builtin == ast::BuiltinOperation::Println)}); return nullptr;
  }
  fail("lowering_invalid_ast", "unknown builtin operation");
}
Value* Lowerer::lowerCall(const ast::CallExpr& n) {
  const auto& f = function(n.callee);
  if (f.builtin != ast::BuiltinOperation::None) {
    if (n.dispatch != ast::DispatchKind::Builtin) fail("lowering_invalid_ast", "builtin dispatch kind missing");
    return lowerBuiltin(n);
  }
  const bool deferred = f.execution != ast::ExecutionKind::Sync;
  if (deferred && (!async_ || !n.task_owner)) fail("lowering_invalid_ast", "async call requires async caller and lexical task owner");
  if (n.arguments.size() != f.parameters.size() || bool(n.receiver) != bool(f.self_parameter)) fail("lowering_invalid_ast", "call receiver/argument count mismatch");
  auto target = functions_.find(n.callee.value); if (target == functions_.end()) fail("lowering_invalid_ast", "callee has no declaration");
  std::vector<Value*> arguments;
  Value* receiver = nullptr;
  if (n.receiver) { receiver = &objectValue(*n.receiver); arguments.push_back(receiver); }
  for (std::size_t i = 0; i < n.arguments.size(); ++i) {
    const auto& argument = n.arguments[i]; const auto& parameter = variable(f.parameters[i]);
    const auto& input = expression(argument.expression);
    if (argument.binding != parameter.binding || !parameterType(input.info.type, parameter.type)) fail("lowering_invalid_ast", "call binding/type mismatch");
    if (parameter.binding == ast::BindingMode::Value ? input.info.category != ast::Category::Value : input.info.category != ast::Category::Borrow) fail("lowering_invalid_ast", "call argument category mismatch");
    const bool raw_reference = parameter.binding != ast::BindingMode::Value &&
                               raw_reference_params_.count(f.parameters[i].value) != 0;
    if (raw_reference) raw_borrow_id_ = argument.expression.value;
    auto* value = emit(argument.expression); raw_borrow_id_.reset(); if (block_->terminated()) return nullptr;
    if (parameter.binding == ast::BindingMode::Value && f.linkage == ast::Linkage::ImportedNative &&
        (builtin(parameter.type, ast::BuiltinKind::String) || type(parameter.type).isAggregate())) {
      auto& descriptor = slot(type(parameter.type)); builder().store(requireValue(value), descriptor); value = &descriptor;
    }
        if (parameter.binding != ast::BindingMode::Value && f.linkage == ast::Linkage::ImportedNative) value = &borrowAddress(requireValue(value));
    arguments.push_back(&requireValue(value));
  }
  Instruction* call = nullptr;
  if (n.dispatch == ast::DispatchKind::Virtual) {
    if (!n.receiver || !receiver || !declaration(n.callee).owner_class) fail("lowering_invalid_ast", "virtual call has no receiver/class");
    const auto* receiver_type = std::get_if<ast::ClassType>(&semanticType(expression(*n.receiver).info.type));
    if (!receiver_type) fail("lowering_invalid_ast", "virtual receiver is not a class");
    auto& layout = classLayout(receiver_type->declaration);
    auto method = std::find(layout.methods.begin(), layout.methods.end(), n.callee.value);
    if (method == layout.methods.end()) fail("lowering_invalid_ast", "method absent from static receiver vtable");
    noteAbiUse(receiver_type->declaration,"virtual-call",{},static_cast<std::size_t>(method-layout.methods.begin()));
    auto& table = readAt(*receiver, 0, context().pointerType()); auto& address = readAt(table, 24+static_cast<std::size_t>(method-layout.methods.begin())*8, context().pointerType());
    std::vector<const Type*> parameters; for (const auto& a : target->second->arguments()) parameters.push_back(&a->type());
    call = &mark(builder().indirectCall(address, target->second->returnType(), parameters, arguments));call->setCallABI(*target->second);
  } else {
    if (n.dispatch != ast::DispatchKind::Direct && n.dispatch != ast::DispatchKind::Super) fail("lowering_invalid_ast", "invalid call dispatch kind");
    noteAbiUse(n.callee,"direct-call");
    call = &mark(builder().call(*target->second, arguments));
  }
  if (!deferred && f.result.mode != ast::ResultMode::Value && f.linkage != ast::Linkage::ImportedNative) borrow_handles_.insert(call);
  if (deferred) {
    auto scope = scope_handles_.find(n.task_owner->value);
    if (scope == scope_handles_.end() || scope_stack_.empty() || scope_stack_.back().id != n.task_owner->value) fail("lowering_invalid_ast", "task owner is not the nearest active lexical block");
    (void)rt("scope_register", context().voidType(), {scope->second, call, &integer(32, f.execution == ast::ExecutionKind::Generator)});
    if (f.execution == ast::ExecutionKind::Async) (void)rt("task_start", context().voidType(), {call});
  }
  if (f.linkage == ast::Linkage::ImportedNative && f.result.mode == ast::ResultMode::Value && type(f.result.type).isAggregate()) return &mark(builder().load(type(f.result.type), *call));
  return call->type().isVoid() ? nullptr : call;
}

void Lowerer::lowerWhile(ast::StmtId id, const ast::WhileStmt& n) {
  if (!builtin(expression(n.condition).info.type, ast::BuiltinKind::Bool) || !std::holds_alternative<ast::BlockExpr>(expression(n.body).payload)) fail("lowering_invalid_ast", "invalid while condition/body");
  auto& test = function_->addBlock(); auto& body = function_->addBlock(); auto& exit = function_->addBlock();
  builder().branch(test); block_ = &test; auto* condition = emit(n.condition);
  if (!block_->terminated()) builder().conditionalBranch(requireValue(condition), body, exit);
  loops_[id.value] = {&exit, &test}; loop_depths_[id.value] = scope_stack_.size(); loop_region_depths_[id.value]=regions_.size(); block_ = &body; (void)emit(n.body);
  if (!block_->terminated()) builder().branch(test);
  loops_.erase(id.value); loop_depths_.erase(id.value); block_ = &exit;
}
void Lowerer::lowerRange(ast::StmtId id, const ast::ForRangeStmt& n) {
  // The AST contract explicitly leaves terminal internal-advance semantics open.
  // A concrete implementation must not choose trap vs wider progression silently.
  if (!options_.wide_range_induction) fail("lowering_pending", "ForRangeStmt: explicitly select wide_range_induction to resolve contract P03");
  if (!builtin(expression(n.start).info.type, ast::BuiltinKind::Int) || !builtin(expression(n.stop).info.type, ast::BuiltinKind::Int) || !builtin(expression(n.step).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "range arguments must be int");
  auto* start = emit(n.start); if (block_->terminated()) return;
  auto* stop = emit(n.stop); if (block_->terminated()) return;
  auto* step = emit(n.step); if (block_->terminated()) return;
  std::optional<std::int64_t> literal_step;
  if (const auto* literal = std::get_if<ast::IntLiteral>(&expression(n.step).payload)) literal_step = literal->value;
  if (literal_step && *literal_step == 0) fail("nova_zero_step", "NOVA-R-ZERO-STEP: constant zero range step");
  if (!literal_step) {
    auto& zero = builder().compare(Predicate::EQ, *step, integer(32, 0)); guard(zero, "NOVA-R-ZERO-STEP", options_.runtime.zero_step_code);
  }
  auto& first = builder().cast(Opcode::SExt, *start, context().intType(64));
  auto& last = builder().cast(Opcode::SExt, *stop, context().intType(64));
  auto& increment = literal_step ? integer(64, *literal_step) : static_cast<Value&>(builder().cast(Opcode::SExt, *step, context().intType(64)));
  auto* preheader = block_;
  const bool direct_variable = !async_ && borrowed_slots_.count(n.variable.value) == 0;
  Value* variable_slot = nullptr;
  if (!direct_variable) {
    auto& s = slot(context().intType(32)); slots_[n.variable.value] = &s; variable_slot = &s;
  } else if (slots_.count(n.variable.value) || values_.count(n.variable.value)) {
    fail("lowering_invalid_ast", "reused loop variable declaration");
  }
  Value* cursor_slot = nullptr;
  if (async_) {
    // Async frames spill values at resume boundaries; keep the cursor in a
    // frame slot there instead of relying on phi renames across suspension.
    cursor_slot = &slot(context().intType(64)); builder().store(first, *cursor_slot);
  }
  auto& test = function_->addBlock(); auto& body = function_->addBlock(); auto& advance = function_->addBlock(); auto& exit = function_->addBlock();
  builder().branch(test); block_ = &test;
  Value* cursor_phi = nullptr;
  Value* current = nullptr;
  if (async_) current = &mark(builder().load(context().intType(64), *cursor_slot));
  else { cursor_phi = &builder().phi(context().intType(64)); current = cursor_phi; static_cast<Instruction*>(cursor_phi)->addIncoming(first, *preheader); }
  auto& positive = builder().compare(Predicate::SGT, increment, integer(64, 0));
  auto& ascending = builder().compare(Predicate::SLT, *current, last); auto& descending = builder().compare(Predicate::SGT, *current, last);
  Value* continues = literal_step ? (*literal_step > 0 ? &ascending : &descending) : &static_cast<Value&>(builder().select(positive, ascending, descending));
  builder().conditionalBranch(*continues, body, exit);
  block_ = &body; auto& element = builder().cast(Opcode::Trunc, *current, context().intType(32));
  if (variable_slot) { builder().store(element, *variable_slot); iterationSlot(n.body,*variable_slot); }
  else values_[n.variable.value] = &element;
  loops_[id.value] = {&exit, &advance}; loop_depths_[id.value] = scope_stack_.size(); loop_region_depths_[id.value]=regions_.size();
  std::optional<std::pair<std::int64_t, std::int64_t>> bounds;
  const auto* start_literal = std::get_if<ast::IntLiteral>(&expression(n.start).payload);
  const auto* stop_literal = std::get_if<ast::IntLiteral>(&expression(n.stop).payload);
  if (start_literal && stop_literal && literal_step && *literal_step != 0) {
    if (*literal_step > 0) bounds = std::make_pair(static_cast<std::int64_t>(start_literal->value),
                                                    static_cast<std::int64_t>(stop_literal->value) - 1);
    else bounds = std::make_pair(static_cast<std::int64_t>(stop_literal->value) + 1,
                                 static_cast<std::int64_t>(start_literal->value));
  }
  std::optional<std::pair<std::int64_t, std::int64_t>> previous_bounds;
  auto previous = loop_bounds_.find(n.variable.value);
  if (previous != loop_bounds_.end()) previous_bounds = previous->second;
  if (bounds) loop_bounds_[n.variable.value] = *bounds;
  (void)emit(n.body); if (!block_->terminated()) builder().branch(advance);
  if (previous_bounds) loop_bounds_[n.variable.value] = *previous_bounds; else loop_bounds_.erase(n.variable.value);
  block_ = &advance; auto& next = builder().add(*current, increment);
  if (async_) builder().store(next, *cursor_slot);
  else static_cast<Instruction*>(cursor_phi)->addIncoming(next, advance);
  builder().branch(test);
  loops_.erase(id.value); loop_depths_.erase(id.value); block_ = &exit;
}
void Lowerer::lowerEach(ast::StmtId id, const ast::ForEachStmt& n) {
  auto* value = emit(n.iterable); if (block_->terminated()) return;
  const auto& semantic = semanticType(expression(n.iterable).info.type);
  if (n.kind == ast::IterableKind::Stream) {
    const auto* stream = std::get_if<ast::StreamType>(&semantic);
    if (!async_ || !stream || !sameType(stream->element, variable(n.variable).type)) fail("lowering_invalid_ast", "stream iteration requires async context and matching element type");
    auto& element = slot(type(stream->element)); slots_[n.variable.value] = &element; if(variable(n.variable).binding==ast::BindingMode::Value)iterationSlot(n.body,element);
    auto& poll = function_->addBlock(); auto& body = function_->addBlock(); auto& next = function_->addBlock(); auto& exit = function_->addBlock();
    builder().branch(poll); block_ = &poll;
    auto& ready = rt("stream_poll", context().intType(1), {&requireValue(value), frame_}); suspendOn(ready);
    auto& present = rt("stream_has_value", context().intType(1), {value}); builder().conditionalBranch(present, body, exit);
    block_ = &body;
    auto& address = rt("stream_value", context().pointerType(), {value});
    Value* source=&address;
    if(function(stream->function).result.mode!=ast::ResultMode::Value) {
      auto& handle=mark(builder().load(context().pointerType(),address));borrow_handles_.insert(&handle);
      if(variable(n.variable).binding!=ast::BindingMode::Value)slots_[n.variable.value]=&handle;
      else source=&borrowAddress(handle);
    } else if(variable(n.variable).binding!=ast::BindingMode::Value)fail("lowering_invalid_ast","value stream cannot produce an alias iteration binding");
    if(variable(n.variable).binding==ast::BindingMode::Value){auto& item=mark(builder().load(type(stream->element),*source));builder().store(item,element);}
    loops_[id.value] = {&exit, &next}; loop_depths_[id.value] = scope_stack_.size(); loop_region_depths_[id.value]=regions_.size(); loop_streams_[id.value] = value;
    (void)emit(n.body); if (!block_->terminated()) builder().branch(next);
    block_ = &next; (void)rt("stream_consume", context().voidType(), {value}); builder().branch(poll);
    loops_.erase(id.value); loop_depths_.erase(id.value); loop_streams_.erase(id.value); block_ = &exit; return;
  }
  Value* data = nullptr; Value* length = nullptr; ast::TypeId element_type{};
  if (n.kind == ast::IterableKind::String || n.kind == ast::IterableKind::StringSlice) {
    if (!builtin(expression(n.iterable).info.type, ast::BuiltinKind::String) || !builtin(variable(n.variable).type, ast::BuiltinKind::Char)) fail("lowering_invalid_ast", "string iterable type mismatch");
    if (expression(n.iterable).info.category != ast::Category::Value) {if(expression(n.iterable).info.category==ast::Category::Borrow)value=&borrowAddress(requireValue(value));value=&builder().load(stringType(),requireValue(value));}
    data = &stringPart(requireValue(value), 0); length = &stringPart(requireValue(value), 1); element_type = variable(n.variable).type;
  } else {
    if (const auto* fixed = std::get_if<ast::FixedArrayType>(&semantic)) element_type = fixed->element;
    else if (const auto* parameter = std::get_if<ast::ArrayParameterType>(&semantic); parameter && parameter->element) element_type = *parameter->element;
    else fail("lowering_invalid_ast", "erased array parameter cannot be iterated");
    if (!sameType(element_type, variable(n.variable).type)) fail("lowering_invalid_ast", "array iteration element type mismatch");
    if (expression(n.iterable).info.category != ast::Category::Value) {if(expression(n.iterable).info.category==ast::Category::Borrow)value=&borrowAddress(requireValue(value));value=&builder().load(arrayType(),requireValue(value));}
    data = &arrayPart(requireValue(value), 0); auto& shape = arrayPart(requireValue(value), 1); length = &shapeValue(shape, 1);
  }
  auto& index = slot(context().intType(64)); builder().store(integer(64, 0), index);
  if (slots_.count(n.variable.value)) fail("lowering_invalid_ast", "reused loop variable declaration");
  auto& element = slot(type(element_type)); slots_[n.variable.value] = &element; iterationSlot(n.body,element);
  auto& test = function_->addBlock(); auto& body = function_->addBlock(); auto& advance = function_->addBlock(); auto& exit = function_->addBlock();
  builder().branch(test); block_ = &test;
  auto& i = builder().load(context().intType(64), index); auto& in_bounds = builder().compare(Predicate::ULT, i, *length); builder().conditionalBranch(in_bounds, body, exit);
  block_ = &body; auto& bytes = builder().mul(i, integer(64, static_cast<std::int64_t>(valueSize(element_type))));
  auto& address = builder().pointerOffset(*data, context().intType(8), bytes); auto& item = mark(builder().load(type(element_type), address)); builder().store(item, element);
  loops_[id.value] = {&exit, &advance}; loop_depths_[id.value] = scope_stack_.size(); loop_region_depths_[id.value]=regions_.size(); (void)emit(n.body); if (!block_->terminated()) builder().branch(advance);
  block_ = &advance; auto& next = builder().add(i, integer(64, 1)); builder().store(next, index); builder().branch(test);
  loops_.erase(id.value); loop_depths_.erase(id.value); block_ = &exit;
}

void Lowerer::emit(ast::StmtId id) {
  const auto& s = statement(id); auto* previous = current_; current_ = &s.node;
  if (active_expr_.size() + active_stmt_.size() > 512 || !active_stmt_.insert(id.value).second) fail("lowering_invalid_ast", "statement cycle or excessive AST depth");
  std::visit(Visit{
    [&](const ast::ExprStmt& n) { if (std::holds_alternative<ast::NoneLiteral>(expression(n.expression).payload)) fail("lowering_invalid_ast", "none is not an expression statement"); auto* discarded = emit(n.expression);
      if (!block_->terminated() && std::holds_alternative<ast::StreamType>(semanticType(expression(n.expression).info.type))) {
        auto& ready = rt("stream_abandon", context().intType(1), {discarded, frame_}); suspendOn(ready);
      }
    },
    [&](const ast::DeclStmt& n) { local(n.declaration); },
    [&](const ast::WhileStmt& n) { lowerWhile(id, n); },
    [&](const ast::ForRangeStmt& n) { lowerRange(id, n); },
    [&](const ast::ForEachStmt& n) { lowerEach(id, n); },
    [&](const ast::ReturnStmt& n) {
      if (n.function.value != function_id_) fail("lowering_invalid_ast", "return targets another function");
      if(n.value && function({function_id_}).result.mode!=ast::ResultMode::Value) {
        const auto& returned=expression(*n.value);
        if(!returned.info.borrow)fail("lowering_invalid_ast","reference result requires explicit provenance facts");
        if(returned.info.borrow) {
          const auto& fact=lookup(unit_.borrows,*returned.info.borrow,"returned borrow");
          if(fact.origin==ast::BorrowOriginKind::LocalSlot || fact.origin==ast::BorrowOriginKind::ParameterSlot) fail("lowering_invalid_ast","reference result cannot refer to a local/parameter slot");
        }
      }
      auto* value = n.value ? emit(*n.value) : nullptr; if (block_->terminated()) return;
      if (async_) {
        const auto& f = function({function_id_});
        if (generator_ && value) fail("lowering_invalid_ast", "generator return cannot carry a value");
        if (!generator_ && !type(f.result.type).isVoid() && (!n.value || !sameType(f.result.type, expression(*n.value).info.type))) fail("lowering_invalid_ast", "async return type mismatch");
        finishTask(value); return;
      }
      exitScopes(0); leaveRegions(0); rootsLeave();
      if (function_->returnType().isVoid()) {
        if (value) fail("lowering_invalid_ast", "void return carries a value");
        mark(builder().retVoid());
      } else {
        const auto& f = function({function_id_});
        if (!n.value || !sameType(f.result.type, expression(*n.value).info.type) ||
            (f.result.mode == ast::ResultMode::Value ? expression(*n.value).info.category != ast::Category::Value : expression(*n.value).info.category != ast::Category::Borrow)) fail("lowering_invalid_ast", "return type/category mismatch");
        mark(builder().ret(requireValue(value)));
      }
    },
    [&](const ast::BreakStmt& n) { auto loop = loops_.find(n.loop.value); if (loop == loops_.end()) fail("lowering_invalid_ast", "break target is not an enclosing loop"); exitScopes(loop_depths_.at(n.loop.value)); leaveRegions(loop_region_depths_.at(n.loop.value));
      if (auto stream = loop_streams_.find(n.loop.value); stream != loop_streams_.end()) { auto& ready = rt("stream_abandon", context().intType(1), {stream->second, frame_}); suspendOn(ready); }
      mark(builder().branch(*loop->second.exit)); },
    [&](const ast::ContinueStmt& n) { auto loop = loops_.find(n.loop.value); if (loop == loops_.end()) fail("lowering_invalid_ast", "continue target is not an enclosing loop"); exitScopes(loop_depths_.at(n.loop.value)); leaveRegions(loop_region_depths_.at(n.loop.value)); mark(builder().branch(*loop->second.next)); },
    [&](const ast::YieldStmt& n) {
      if (!async_ || !generator_ || n.function.value != function_id_ || !sameType(function({function_id_}).result.type, expression(n.value).info.type)) fail("lowering_invalid_ast", "invalid generator yield");
      const auto mode=function({function_id_}).result.mode;
      if(mode==ast::ResultMode::Value ? expression(n.value).info.category!=ast::Category::Value : expression(n.value).info.category!=ast::Category::Borrow || !expression(n.value).info.borrow)fail("lowering_invalid_ast","yield category/provenance does not match generator result mode");
      auto* value = emit(n.value); if (block_->terminated()) return;
      writeAt(*frame_, result_offset_, requireValue(value));
      auto& next = function_->addBlock(); const auto state = static_cast<unsigned>(states_.size()+1); states_.push_back({state, &next});
      writeAt(*frame_, 0, integer(32, state)); auto& task = readAt(*frame_, 8, context().pointerType());
      (void)rt("stream_publish", context().voidType(), {&task}); builder().retVoid(); block_ = &next;
    }
  }, s.payload);
  active_stmt_.erase(id.value); current_ = previous;
}
#include "Borrowing.inc"
#include "Constants.inc"
#include "Managed.inc"
#include "Async.inc"
} // namespace

Result<LoweredModule> lower(const ast::TranslationUnit& unit, const LoweringOptions& options) {
  try { return Lowerer(unit, options).run(); }
  catch (const Rejected& failure) { return Failure(failure.diagnostic); }
  catch (const std::bad_alloc&) { throw; }
  catch (const std::exception& error) {
    diagnostics::Registry registry;
    return Failure((DiagnosticBuilder(registry.get("lowering_invalid_ast")) << error.what()).build());
  }
}
Result<std::string> emitBackendIR(const ir::Module& module, bool verify_first) {
  diagnostics::Registry registry;
  if (module.target().triple != "x86_64-unknown-linux-gnu")
    return Failure((DiagnosticBuilder(registry.get("lowering_target")) << "backend profile requires x86_64-unknown-linux-gnu").build());
  if (!module.target().data_layout.empty() && module.target().data_layout != backendDataLayout)
    return Failure((DiagnosticBuilder(registry.get("lowering_target")) << "data layout does not match the LLVM-18 x86-64 Linux profile").build());
  if (verify_first) {
    const auto diagnostics = ir::verify(module);
    if (!diagnostics.empty()) {
      std::vector<diagnostics::Diagnostic> result;
      for (const auto& d : diagnostics) {
        diagnostics::Position position;
        if (d.instruction && d.instruction->sourceLocation()) {
          const auto& source = *d.instruction->sourceLocation(); position = {source.file, source.line, source.column, {}, false};
        }
        auto builder = DiagnosticBuilder(registry.get("lowering_invalid_ir"), position); builder << d.message;
        if (d.function) builder.context({"function", d.function->name(), {}});
        result.push_back(builder.build());
      }
      return Failure(std::move(result));
    }
  }
  return ir::print(module, false);
}
} // namespace nvc::lowering
