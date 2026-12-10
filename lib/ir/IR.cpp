#include "nvc/ir/IR.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <set>

namespace nvc::ir {
namespace {
void require(bool condition, const char* message) {
  if (!condition) throw std::invalid_argument(message);
}

void sameContext(const Type& type, const Context& context) {
  require(&type.context() == &context, "IR type belongs to a different context");
}
} // namespace

Type::Type(Context& context, TypeKind kind, unsigned bits)
    : context_(context), kind_(kind), bits_(bits) {}

bool Type::isFirstClass() const noexcept {
  return kind_ == TypeKind::Integer || kind_ == TypeKind::Double || kind_ == TypeKind::Pointer;
}
const Type& Type::elementType(std::size_t index) const {
  if (index >= count_) throw std::out_of_range("aggregate element index");
  return *elements_.at(kind_ == TypeKind::Array ? 0 : index);
}

Value::Value(const Type& type, ValueKind kind) : type_(type), kind_(kind) {}
Value::~Value() { assert(uses_.empty() && "destroying an IR value with live uses"); }
bool Value::setLocalName(std::string name) {
  Function* function = nullptr;
  if (kind_ == ValueKind::Argument) function = &static_cast<Argument*>(this)->function();
  if (kind_ == ValueKind::BasicBlock) function = &static_cast<BasicBlock*>(this)->function();
  if (kind_ == ValueKind::Instruction && !type().isVoid()) function = &static_cast<Instruction*>(this)->block().function();
  require(function != nullptr, "only arguments, blocks and result instructions have local names");
  if (name == local_name_) return false;
  auto unique = [&](const Value& other) {
    require(&other == this || name.empty() || other.localName() != name, "duplicate function-local name");
  };
  for (const auto& argument : function->arguments()) unique(*argument);
  for (const auto& block : function->blocks()) {
    unique(*block); for (const auto& instruction : block->instructions()) unique(*instruction);
  }
  local_name_ = std::move(name); function->noteMutation(false); return true;
}
void Value::addUse(Use& use) { uses_.push_back(&use); }
void Value::removeUse(Use& use) noexcept {
  auto found = std::find(uses_.begin(), uses_.end(), &use);
  assert(found != uses_.end());
  if (found != uses_.end()) uses_.erase(found);
}

void Value::replaceAllUsesWith(Value& replacement) {
  require(&type() == &replacement.type(), "replacement must have the same IR type");
  if (&replacement == this) return;
  while (!uses_.empty()) uses_.back()->set(&replacement);
}

Use::Use(Instruction& user, Value& value) : user_(user) { set(&value); }
Use::~Use() { set(nullptr); }
void Use::set(Value* value) {
  if (value == value_) return;
  const bool cfg = user_.isTerminator() &&
      ((value_ && value_->kind() == ValueKind::BasicBlock) ||
       (value && value->kind() == ValueKind::BasicBlock));
  // Register first: allocation failure must leave the old edge intact.
  if (value) value->addUse(*this);
  if (value_) value_->removeUse(*this);
  value_ = value;
  user_.block().function().noteMutation(cfg);
}

ConstantInt::ConstantInt(const Type& type, std::uint64_t bits)
    : Value(type, ValueKind::ConstantInt), bits_(bits) {}

Context::Context()
    : void_(*this, TypeKind::Void), double_(*this, TypeKind::Double),
      pointer_(*this, TypeKind::Pointer), label_(*this, TypeKind::Label), null_(pointer_) {}
Context::~Context() = default;

ConstantFloat& Context::floating(std::uint64_t bits) {
  auto& value = floats_[bits];
  if (!value) value.reset(new ConstantFloat(double_, bits));
  return *value;
}

const Type& Context::intType(unsigned bits) {
  require(bits >= 1 && bits <= 64, "initial IR subset supports integer widths 1..64");
  auto& type = integers_[bits];
  if (!type) type.reset(new Type(*this, TypeKind::Integer, bits));
  return *type;
}
const Type& Context::arrayType(const Type& element, std::size_t count) {
  sameContext(element, *this);
  require(element.isStorable() && count > 0, "array requires storable elements and a positive count");
  for (const auto& type : aggregates_)
    if (type->kind() == TypeKind::Array && type->count_ == count && type->elements_[0] == &element)
      return *type;
  auto type = std::unique_ptr<Type>(new Type(*this, TypeKind::Array));
  type->count_ = count; type->elements_ = {&element};
  aggregates_.push_back(std::move(type));
  return *aggregates_.back();
}
const Type& Context::structureType(const std::vector<const Type*>& elements) {
  require(!elements.empty(), "initial structure subset requires at least one field");
  for (const auto* element : elements) {
    require(element != nullptr && element->isStorable(), "structure requires storable fields");
    sameContext(*element, *this);
  }
  for (const auto& type : aggregates_)
    if (type->kind() == TypeKind::Structure && type->elements_ == elements) return *type;
  auto type = std::unique_ptr<Type>(new Type(*this, TypeKind::Structure));
  type->count_ = elements.size(); type->elements_ = elements;
  aggregates_.push_back(std::move(type));
  return *aggregates_.back();
}

ConstantInt& Context::integer(const Type& type, std::uint64_t bits) {
  sameContext(type, *this);
  require(type.isInteger(), "integer constant requires an integer type");
  if (type.bits() < 64) bits &= (std::uint64_t{1} << type.bits()) - 1;
  auto& constant = constants_[{type.bits(), bits}];
  if (!constant) constant.reset(new ConstantInt(type, bits));
  return *constant;
}

Argument::Argument(const Type& type, Function& function, std::size_t index)
    : Value(type, ValueKind::Argument), function_(function), index_(index) {}

void Argument::setZeroExtend(bool value) {
  require(!value || (type().isInteger() && type().bits() <= 32), "zeroext requires a small integer argument");
  if(zero_extend_!=value){zero_extend_=value;function_.noteMutation(false);}
}
void Function::setReturnZeroExtend(bool value) {
  require(!value || (return_type_.isInteger() && return_type_.bits() <= 32), "zeroext requires a small integer result");
  if(return_zero_extend_!=value){return_zero_extend_=value;noteMutation(false);}
}
void Instruction::setCallABI(const Function& prototype) {
  require(isCall() && &type()==&prototype.returnType() && operandCount()==prototype.arguments().size()+1, "call ABI prototype mismatch");
  call_return_zero_extend_=prototype.returnZeroExtend();call_argument_zero_extend_.clear();
  for(std::size_t i=0;i<prototype.arguments().size();++i){require(&operand(i+1).type()==&prototype.argument(i).type(),"call ABI argument mismatch");call_argument_zero_extend_.push_back(prototype.argument(i).zeroExtend());}
  block_.function().noteMutation(false);
}

Instruction::Instruction(const Type& type, Opcode opcode, BasicBlock& block,
                         const std::vector<Value*>& operands, Predicate predicate,
                         const Type* memory_type, bool is_volatile)
    : Value(type, ValueKind::Instruction), opcode_(opcode), predicate_(predicate), block_(block),
      memory_type_(memory_type), volatile_(is_volatile) {
  for (auto* value : operands) {
    require(value != nullptr, "null instruction operand");
    appendOperand(*value);
  }
}
Instruction::~Instruction() = default;

bool Instruction::isTerminator() const noexcept {
  return opcode_ == Opcode::Br || opcode_ == Opcode::CondBr || opcode_ == Opcode::Ret ||
         opcode_ == Opcode::Unreachable;
}
Value& Instruction::operand(std::size_t index) const { return *operands_.at(index)->value(); }
const Use& Instruction::operandUse(std::size_t index) const { return *operands_.at(index); }
void Instruction::setOperand(std::size_t index, Value& value) {
  sameContext(value.type(), type().context());
  operands_.at(index)->set(&value);
}
void Instruction::appendOperand(Value& value) {
  sameContext(value.type(), type().context());
  operands_.push_back(std::unique_ptr<Use>(new Use(*this, value)));
}
void Instruction::dropReferences() noexcept { operands_.clear(); }
void Instruction::setSourceLocation(SourceLocation location) {
  require(!location.file.empty() && location.line != 0, "source location needs file and line");
  source_location_ = std::move(location); block_.function().noteMutation(false);
}
void Instruction::setDebugReferences(std::vector<DebugId> references) {
  auto& module = block_.function().module();
  for (auto id : references) module.debugRecord(id);
  debug_references_ = std::move(references); block_.function().noteMutation(false);
}
void Instruction::setAlignment(unsigned alignment) {
  require((opcode_ == Opcode::Load || opcode_ == Opcode::Store || opcode_ == Opcode::Alloca) &&
          alignment && (alignment & (alignment-1)) == 0, "invalid memory alignment");
  alignment_ = alignment; block_.function().noteMutation(false);
}
void Instruction::copySourceMetadata(const Instruction& source) {
  alignment_ = source.alignment_;
  call_return_zero_extend_ = source.call_return_zero_extend_;
  call_argument_zero_extend_ = source.call_argument_zero_extend_;
  require(source.debug_references_.empty() || &source.block().function().module() == &block_.function().module(),
          "debug records belong to another module");
  source_location_ = source.source_location_; debug_references_ = source.debug_references_;
}
const Type* Instruction::indexedType() const noexcept {
  if (opcode_ != Opcode::GEP || !memory_type_ || !memory_type_->isStorable() ||
      operandCount() < 2 || operand(0).type().kind() != TypeKind::Pointer) return nullptr;
  const Type* result = memory_type_;
  for (std::size_t i = 1; i < operandCount(); ++i) {
    const auto& index = operand(i);
    if (index.kind() != ValueKind::ConstantInt || !index.type().isInteger() || index.type().bits() != 32)
      return nullptr;
    const auto n = static_cast<const ConstantInt&>(index).bits();
    if (i == 1) { if (n != 0) return nullptr; }
    else {
      if (!result->isAggregate() || n >= result->elementCount()) return nullptr;
      result = &result->elementType(static_cast<std::size_t>(n));
    }
  }
  return result;
}

void Instruction::addIncoming(Value& value, BasicBlock& predecessor) {
  require(opcode_ == Opcode::Phi, "incoming edges require a phi instruction");
  require(&value.type() == &type(), "phi incoming value has the wrong type");
  require(&predecessor.function() == &block_.function(), "phi predecessor is in another function");
  operands_.reserve(operands_.size() + 2);
  // Keep the pair atomic if allocation fails.
  auto value_use = std::unique_ptr<Use>(new Use(*this, value));
  auto block_use = std::unique_ptr<Use>(new Use(*this, predecessor));
  operands_.push_back(std::move(value_use));
  operands_.push_back(std::move(block_use));
}
void Instruction::setIncoming(const std::vector<std::pair<Value*, BasicBlock*>>& incoming) {
  require(opcode_ == Opcode::Phi, "incoming edges require phi");
  for (const auto& edge : incoming) {
    require(edge.first && edge.second && &edge.first->type() == &type() &&
            &edge.second->function() == &block_.function(), "invalid phi incoming edge");
  }
  std::vector<std::unique_ptr<Use>> replacement;
  replacement.reserve(incoming.size() * 2);
  for (const auto& edge : incoming) {
    replacement.push_back(std::unique_ptr<Use>(new Use(*this, *edge.first)));
    replacement.push_back(std::unique_ptr<Use>(new Use(*this, *edge.second)));
  }
  operands_.swap(replacement);
}
void Instruction::setCallArguments(const std::vector<Value*>& arguments) {
  require(opcode_ == Opcode::Call && operand(0).kind() == ValueKind::Function, "direct call required");
  auto& callee = static_cast<Function&>(operand(0));
  require(arguments.size() == callee.arguments().size(), "updated call arity mismatch");
  for (std::size_t i = 0; i < arguments.size(); ++i)
    require(arguments[i] && &arguments[i]->type() == &callee.argument(i).type(), "updated call type mismatch");
  std::vector<std::unique_ptr<Use>> replacement;
  replacement.reserve(arguments.size() + 1);
  replacement.push_back(std::unique_ptr<Use>(new Use(*this, callee)));
  for (auto* argument : arguments) replacement.push_back(std::unique_ptr<Use>(new Use(*this, *argument)));
  operands_.swap(replacement);setCallABI(callee);
}

BasicBlock::BasicBlock(Function& function)
    : Value(function.type().context().labelType(), ValueKind::BasicBlock), function_(function) {}
bool BasicBlock::terminated() const noexcept {
  return !instructions_.empty() && instructions_.back()->isTerminator();
}
Instruction& BasicBlock::append(std::unique_ptr<Instruction> instruction) {
  const bool cfg = instruction->isTerminator();
  instructions_.push_back(std::move(instruction));
  function_.noteMutation(cfg);
  return *instructions_.back();
}
Instruction& BasicBlock::insertPhi(const Type& type) {
  sameContext(type, this->type().context());
  require(type.isValueType(), "phi requires a first-class type");
  auto instruction = std::unique_ptr<Instruction>(
      new Instruction(type, Opcode::Phi, *this, {}, Predicate::EQ));
  auto* result = instruction.get();
  auto position = std::find_if(instructions_.begin(), instructions_.end(),
                               [](const auto& item) { return item->opcode() != Opcode::Phi; });
  instructions_.insert(position, std::move(instruction));
  function_.noteMutation(false);
  return *result;
}
Instruction& BasicBlock::insertAlloca(const Type& type) {
  sameContext(type, this->type().context());
  require(type.isStorable(), "alloca requires a storable type");
  auto instruction = std::unique_ptr<Instruction>(new Instruction(
      type.context().pointerType(), Opcode::Alloca, *this, {}, Predicate::EQ, &type));
  auto* result = instruction.get();
  auto position = std::find_if(instructions_.begin(), instructions_.end(),
                             [](const auto& item) { return item->opcode() != Opcode::Phi; });
  instructions_.insert(position, std::move(instruction));
  function_.noteMutation(false);
  return *result;
}
Instruction& BasicBlock::cloneBeforeTerminator(const Instruction& source, const std::vector<Value*>& operands) {
  require(terminated(), "clone requires a destination terminator");
  return cloneBefore(*instructions_.back(), source, operands);
}
Instruction& BasicBlock::cloneBefore(Instruction& position, const Instruction& source, const std::vector<Value*>& operands) {
  require(&position.block() == this && position.opcode() != Opcode::Phi &&
          !source.isTerminator() && source.opcode() != Opcode::Phi, "invalid clone insertion position");
  sameContext(source.type(), type().context());
  require(operands.size() == source.operandCount(), "cloned operand count mismatch");
  auto instruction = std::unique_ptr<Instruction>(new Instruction(source.type(), source.opcode(),
      *this, operands, source.predicate(), source.memoryType(), source.isVolatile()));
  instruction->copySourceMetadata(source);
  auto* result = instruction.get();
  auto found = std::find_if(instructions_.begin(), instructions_.end(), [&](const auto& item) { return item.get() == &position; });
  require(found != instructions_.end(), "clone position is not in block");
  instructions_.insert(found, std::move(instruction));
  function_.noteMutation(false);
  return *result;
}
void BasicBlock::erase(Instruction& instruction) {
  require(&instruction.block() == this, "instruction is in another block");
  require(instruction.uses().empty(), "cannot erase an instruction with live uses");
  auto found = std::find_if(instructions_.begin(), instructions_.end(),
                            [&](const auto& item) { return item.get() == &instruction; });
  require(found != instructions_.end(), "instruction is not in this block");
  const bool cfg = instruction.isTerminator();
  instructions_.erase(found);
  function_.noteMutation(cfg);
}

GlobalVariable::GlobalVariable(Module& module, std::string name, const Type& type, std::uint64_t bits,
                               bool constant, Linkage linkage, bool unnamed_address)
    : Value(module.context().pointerType(), ValueKind::GlobalVariable), module_(module), name_(std::move(name)),
      value_type_(type), initializer_bits_(bits), constant_(constant), linkage_(linkage), unnamed_address_(unnamed_address) {}
bool GlobalVariable::setConstant(bool value) noexcept {
  if (constant_ == value) return false;
  constant_ = value; ++module_.revision_; return true;
}
bool GlobalVariable::setLinkage(Linkage linkage) noexcept {
  if (linkage_ == linkage) return false;
  linkage_ = linkage; ++module_.revision_; return true;
}
Function::Function(Module& module, std::string name, const Type& result,
                   const std::vector<const Type*>& parameters, bool declaration, Linkage linkage)
    : Value(module.context().pointerType(), ValueKind::Function), module_(module),
      name_(std::move(name)), return_type_(result), declaration_(declaration), linkage_(linkage) {
  for (auto* type : parameters)
    arguments_.push_back(std::unique_ptr<Argument>(new Argument(*type, *this, arguments_.size())));
}
Argument& Function::argument(std::size_t index) const { return *arguments_.at(index); }
BasicBlock& Function::addBlock() {
  require(!declaration_, "cannot add a block to an external declaration");
  blocks_.push_back(std::unique_ptr<BasicBlock>(new BasicBlock(*this)));
  noteMutation(true);
  return *blocks_.back();
}
BasicBlock& Function::addEntryBlock() {
  require(!declaration_, "cannot add an entry to a declaration");
  auto block = std::unique_ptr<BasicBlock>(new BasicBlock(*this)); auto* result = block.get();
  blocks_.insert(blocks_.begin(), std::move(block)); noteMutation(true); return *result;
}
void Function::noteMutation(bool cfg) noexcept {
  ++revision_;
  ++module_.revision_;
  if (cfg) ++cfg_revision_;
}
FunctionAttributes Function::attributes() const noexcept {
  return attributes_revision_ == module_.revision() ? attributes_ : FunctionAttributes{};
}
bool Function::setLinkage(Linkage linkage) {
  require(!declaration_ || linkage == Linkage::External, "internal function requires a definition");
  if (linkage_ == linkage) return false;
  linkage_ = linkage; noteMutation(false); return true;
}
bool Function::setInferredAttributes(FunctionAttributes attributes) noexcept {
  const auto old = this->attributes();
  const bool changed = old.memory != attributes.memory || old.no_recurse != attributes.no_recurse;
  attributes_ = attributes; attributes_revision_ = module_.revision();
  return changed;
}
void Function::setDebugInfo(DebugId id) {
  require(module_.debugRecord(id).kind == DebugRecordKind::Subprogram, "function requires subprogram debug record");
  debug_info_ = id; noteMutation(false);
}
void Function::eraseInstructions(const std::vector<Instruction*>& instructions) {
  const std::set<Instruction*> removed(instructions.begin(), instructions.end());
  require(removed.size() == instructions.size(), "duplicate instruction in erase set");
  for (const auto* instruction : instructions) {
    require(instruction && &instruction->block().function() == this,
            "erase set contains an instruction from another function");
    for (const auto* use : instruction->uses())
      require(removed.count(&use->user()) != 0, "erase set has an external live user");
  }
  for (auto* instruction : instructions) instruction->dropReferences();
  for (auto* instruction : instructions) instruction->block().erase(*instruction);
}
void Function::eraseBlocks(const std::vector<BasicBlock*>& blocks) {
  const std::set<BasicBlock*> removed(blocks.begin(), blocks.end());
  require(removed.size() == blocks.size(), "duplicate block in erase set");
  require(blocks_.empty() || !removed.count(blocks_.front().get()), "cannot erase function entry");
  for (const auto* block : blocks) {
    require(block && &block->function() == this, "block erase set belongs to another function");
    for (const auto* use : block->uses())
      require(removed.count(&use->user().block()) != 0, "block erase set has external CFG/phi users");
    for (const auto& instruction : block->instructions())
      for (const auto* use : instruction->uses())
        require(removed.count(&use->user().block()) != 0, "block erase set has external value users");
  }
  for (const auto* block : blocks)
    for (const auto& instruction : block->instructions()) instruction->dropReferences();
  blocks_.erase(std::remove_if(blocks_.begin(), blocks_.end(),
                              [&](const auto& item) { return removed.count(item.get()) != 0; }), blocks_.end());
  if (!blocks.empty()) noteMutation(true);
}
void Function::eraseUnusedArguments(const std::vector<std::size_t>& indices) {
  require(!declaration_ && linkage_ == Linkage::Internal, "cannot change an external function signature");
  const std::set<std::size_t> removed(indices.begin(), indices.end());
  require(removed.size() == indices.size(), "duplicate removed argument index");
  for (auto index : removed)
    require(index < arguments_.size() && arguments_[index]->uses().empty(), "argument is used or out of range");
  std::vector<std::pair<Instruction*, std::vector<Value*>>> calls;
  for (const auto* use : uses()) {
    auto& user = use->user();
    require(user.opcode() == Opcode::Call && &user.operandUse(0) == use, "function address escapes");
    std::vector<Value*> actuals;
    for (std::size_t i = 0; i < arguments_.size(); ++i)
      if (!removed.count(i)) actuals.push_back(&user.operand(i + 1));
    calls.push_back({&user, std::move(actuals)});
  }
  arguments_.erase(std::remove_if(arguments_.begin(), arguments_.end(),
                                 [&](const auto& argument) { return removed.count(argument->index()) != 0; }), arguments_.end());
  for (std::size_t i = 0; i < arguments_.size(); ++i) arguments_[i]->index_ = i;
  if (!indices.empty()) noteMutation(false);
  for (const auto& call : calls) call.first->setCallArguments(call.second);
}

Module::Module(Context& context, std::string name, TargetDescription target)
    : context_(context), name_(std::move(name)), target_(std::move(target)) {}
Module::~Module() {
  // Break all instruction edges before destroying any function, argument or block.
  for (const auto& function : functions_)
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions()) instruction->dropReferences();
}

Function& Module::addFunction(std::string name, const Type& result,
                             const std::vector<const Type*>& parameters, bool declaration,
                             Linkage linkage) {
  require(!declaration || linkage == Linkage::External, "internal function requires a definition");
  require(!name.empty(), "function name must not be empty");
  sameContext(result, context_);
  require(result.isVoid() || result.isValueType(), "invalid function result type");
  for (auto* type : parameters) {
    require(type != nullptr, "null parameter type");
    sameContext(*type, context_);
    require(type->isValueType(), "invalid function parameter type");
  }
  if (!symbols_.insert(name).second) {
    for (const auto& global : globals_) require(global->name() != name, "function collides with global symbol");
    for (const auto& item : functions_) require(item->name() != name, "duplicate function symbol");
    for (const auto& value : data_) require(value->name() != name, "function collides with data symbol");
    require(false, "duplicate symbol");
  }
  functions_.push_back(std::unique_ptr<Function>(
      new Function(*this, std::move(name), result, parameters, declaration, linkage)));
  ++revision_;
  return *functions_.back();
}
GlobalVariable& Module::addGlobal(std::string name, const Type& type, std::uint64_t bits,
                                 bool constant, Linkage linkage, bool unnamed_address) {
  require(!name.empty() && type.isInteger(), "initial global subset requires a name and integer type");
  sameContext(type, context_);
  const auto normalized = context_.integer(type, bits).bits();
  if (!symbols_.insert(name).second) {
    for (const auto& item : functions_) require(item->name() != name, "duplicate global symbol");
    for (const auto& item : globals_) require(item->name() != name, "duplicate global symbol");
    for (const auto& value : data_) require(value->name() != name, "global collides with data symbol");
    require(false, "duplicate symbol");
  }
  globals_.push_back(std::unique_ptr<GlobalVariable>(new GlobalVariable(
      *this, std::move(name), type, normalized, constant, linkage, unnamed_address)));
  ++revision_; return *globals_.back();
}
GlobalVariable& Module::addScalarGlobal(std::string name, Value& initializer, bool constant, Linkage linkage) {
  if (initializer.kind() == ValueKind::ConstantInt) return addGlobal(std::move(name), initializer.type(), static_cast<ConstantInt&>(initializer).bits(), constant, linkage);
  require(initializer.kind() == ValueKind::ConstantFloat || initializer.kind() == ValueKind::NullPointer, "global initializer must be a scalar constant");
  auto& global = addExternalGlobal(std::move(name), initializer.type(), constant);
  global.has_initializer_ = true; global.scalar_initializer_ = &initializer; global.linkage_ = linkage;
  return global;
}
GlobalVariable& Module::addStringGlobal(std::string name, const Type& type, DataConstant& bytes, bool constant, Linkage linkage) {
  require(&bytes.module() == this && type.kind() == TypeKind::Structure && type.elementCount() == 2 &&
          type.elementType(0).kind() == TypeKind::Pointer && type.elementType(1).isInteger() && type.elementType(1).bits() == 64, "invalid string global type/data");
  auto& global = addExternalGlobal(std::move(name), type, constant);
  global.has_initializer_ = true; global.string_initializer_ = &bytes; global.string_length_ = bytes.bytes().size(); global.linkage_ = linkage;
  return global;
}
GlobalVariable& Module::addPointerPairGlobal(std::string name, const Type& type, DataConstant& first, DataConstant& second, bool constant, Linkage linkage) {
  require(&first.module() == this && &second.module() == this && type.kind() == TypeKind::Structure && type.elementCount() == 2 &&
          type.elementType(0).kind() == TypeKind::Pointer && type.elementType(1).kind() == TypeKind::Pointer, "invalid pointer-pair global");
  auto& global = addExternalGlobal(std::move(name), type, constant);
  global.has_initializer_ = true; global.string_initializer_ = &first; global.pointer_pair_second_ = &second; global.linkage_ = linkage;
  return global;
}
GlobalVariable& Module::addExternalGlobal(std::string name, const Type& type, bool constant) {
  require(!name.empty() && type.isValueType(), "invalid external global type/name"); sameContext(type, context_);
  if (!symbols_.insert(name).second) {
    for (const auto& value : globals_) require(value->name() != name, "duplicate global symbol");
    for (const auto& value : data_) require(value->name() != name, "duplicate data symbol");
    for (const auto& value : functions_) require(value->name() != name, "duplicate function symbol");
    require(false, "duplicate symbol");
  }
  auto value = std::unique_ptr<GlobalVariable>(new GlobalVariable(*this, std::move(name), type, 0, constant, Linkage::External, false));
  value->has_initializer_ = false; globals_.push_back(std::move(value)); ++revision_; return *globals_.back();
}
void Module::eraseGlobals(const std::vector<GlobalVariable*>& globals) {
  const std::set<GlobalVariable*> removed(globals.begin(), globals.end());
  require(removed.size() == globals.size(), "duplicate global in erase set");
  std::vector<std::string> names;
  names.reserve(globals.size());
  for (const auto* global : globals) {
    require(global && &global->module() == this && global->uses().empty(), "cannot erase a foreign or used global");
    names.push_back(global->name());
  }
  globals_.erase(std::remove_if(globals_.begin(), globals_.end(),
                               [&](const auto& item) { return removed.count(item.get()) != 0; }), globals_.end());
  for (const auto& name : names) symbols_.erase(name);
  if (!globals.empty()) ++revision_;
}
const DebugRecord& Module::debugRecord(DebugId id) const {
  auto found = std::find_if(debug_records_.begin(), debug_records_.end(), [&](const auto& record) { return record.id == id; });
  if (found == debug_records_.end()) throw std::invalid_argument("unknown debug record");
  return *found;
}
DebugId Module::addDebugRecord(DebugRecordKind kind, std::string name, std::vector<DebugId> references) {
  for (auto id : references) debugRecord(id);
  const auto id = next_debug_id_++;
  debug_records_.push_back({id, kind, std::move(name), std::move(references)}); ++revision_; return id;
}
void Module::setDebugReferences(DebugId id, std::vector<DebugId> references) {
  debugRecord(id); for (auto reference : references) debugRecord(reference);
  for (auto& record : debug_records_) if (record.id == id) { record.references = std::move(references); break; }
  ++revision_;
}
void Module::addDebugRoot(DebugId id) {
  debugRecord(id);
  if (std::find(debug_roots_.begin(), debug_roots_.end(), id) == debug_roots_.end()) { debug_roots_.push_back(id); ++revision_; }
}
void Module::eraseDebugRecords(const std::vector<DebugId>& records) {
  const std::set<DebugId> removed(records.begin(), records.end());
  for (auto id : removed) debugRecord(id);
  auto retained = [&](DebugId id) { require(!removed.count(id), "debug record has a live reference"); };
  for (auto id : debug_roots_) retained(id);
  for (const auto& function : functions_) {
    if (function->debugInfo()) retained(*function->debugInfo());
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions())
        for (auto id : instruction->debugReferences()) retained(id);
  }
  for (const auto& record : debug_records_)
    if (!removed.count(record.id)) for (auto id : record.references) retained(id);
  debug_records_.erase(std::remove_if(debug_records_.begin(), debug_records_.end(),
                                     [&](const auto& record) { return removed.count(record.id) != 0; }), debug_records_.end());
  if (!records.empty()) ++revision_;
}
void Module::eraseFunctions(const std::vector<Function*>& functions) {
  const std::set<Function*> removed(functions.begin(), functions.end());
  require(removed.size() == functions.size(), "duplicate function in erase set");
  std::vector<std::string> names;
  names.reserve(functions.size());
  for (const auto* function : functions) {
    require(function && &function->module() == this, "function is in another module");
    for (const auto* use : function->uses())
      require(removed.count(&use->user().block().function()) != 0,
              "function erase set has external live users");
    for (const auto& data : data_)
      for (const auto& relocation : data->relocations())
        require(relocation.target != function, "function erase set has external data references");
    names.push_back(function->name());
  }
  for (const auto* function : functions)
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions()) instruction->dropReferences();
  functions_.erase(std::remove_if(functions_.begin(), functions_.end(),
                                [&](const auto& item) { return removed.count(item.get()) != 0; }),
                   functions_.end());
  for (const auto& name : names) symbols_.erase(name);
  if (!functions.empty()) ++revision_;
}

DataConstant& Module::addData(std::string name, std::string bytes) {
  require(!name.empty(), "data symbol must not be empty");
  if (!symbols_.insert(name).second) {
    for (const auto& value : data_) require(value->name() != name, "duplicate data symbol");
    for (const auto& value : globals_) require(value->name() != name, "duplicate global symbol");
    for (const auto& value : functions_) require(value->name() != name, "duplicate function symbol");
    require(false, "duplicate symbol");
  }
  auto value = std::unique_ptr<DataConstant>(new DataConstant(*this, std::move(name), std::move(bytes), context_.pointerType()));
  data_.push_back(std::move(value)); ++revision_; return *data_.back();
}

DataConstant& Module::addData(std::string name, std::string bytes, std::vector<DataRelocation> relocations, bool constant) {
  std::sort(relocations.begin(), relocations.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });
  std::size_t end = 0;
  for (const auto& relocation : relocations) {
    require(relocation.target != nullptr, "data relocation has no target");
    const Module* target_module = nullptr;
    if (relocation.target->kind() == ValueKind::DataConstant)
      target_module = &static_cast<const DataConstant&>(*relocation.target).module();
    else if (relocation.target->kind() == ValueKind::Function)
      target_module = &static_cast<const Function&>(*relocation.target).module();
    require(target_module == this && relocation.offset >= end &&
            relocation.offset <= bytes.size() && bytes.size()-relocation.offset >= 8, "invalid or overlapping data relocation");
    end = relocation.offset+8;
  }
  auto& data = addData(std::move(name), std::move(bytes)); data.relocations_ = std::move(relocations); data.constant_ = constant; return data;
}

Instruction& Builder::emit(const Type& type, Opcode opcode, const std::vector<Value*>& operands,
                           Predicate predicate, const Type* memory_type, bool is_volatile) {
  sameContext(type, block_->type().context());
  require(before_ || !block_->terminated(), "cannot insert after a terminator");
  auto value = std::unique_ptr<Instruction>(new Instruction(type, opcode, *block_, operands, predicate, memory_type, is_volatile));
  if (!before_) return block_->append(std::move(value));
  require(!before_->isTerminator() || !value->isTerminator(), "cannot insert a second terminator");
  auto found = std::find_if(block_->instructions_.begin(), block_->instructions_.end(), [&](const auto& item) { return item.get() == before_; });
  require(found != block_->instructions_.end() && before_->opcode() != Opcode::Phi, "invalid insertion point");
  auto* result = value.get(); block_->instructions_.insert(found, std::move(value));
  block_->function().noteMutation(result->isTerminator()); return *result;
}
Instruction& Builder::arithmetic(Opcode opcode, Value& left, Value& right) {
  require(left.type().isInteger() && &left.type() == &right.type(),
          "integer arithmetic requires matching integer types");
  return emit(left.type(), opcode, {&left, &right});
}
Instruction& Builder::add(Value& left, Value& right) { return arithmetic(Opcode::Add, left, right); }
Instruction& Builder::sub(Value& left, Value& right) { return arithmetic(Opcode::Sub, left, right); }
Instruction& Builder::mul(Value& left, Value& right) { return arithmetic(Opcode::Mul, left, right); }
Instruction& Builder::binary(Opcode opcode, Value& left, Value& right) {
  switch (opcode) {
  case Opcode::Add: case Opcode::Sub: case Opcode::Mul: case Opcode::SDiv:
  case Opcode::SRem: case Opcode::And: case Opcode::Or: case Opcode::Xor:
    return arithmetic(opcode, left, right);
  case Opcode::FAdd: case Opcode::FSub: case Opcode::FMul: case Opcode::FDiv:
    require(left.type().kind() == TypeKind::Double && &left.type() == &right.type(), "floating binary type mismatch");
    return emit(left.type(), opcode, {&left, &right});
  default: throw std::invalid_argument("unsupported binary opcode");
  }
}
Instruction& Builder::cast(Opcode opcode, Value& value, const Type& destination) {
  const auto& source = value.type();
  bool valid = false;
  if (source.isInteger() && destination.isInteger()) {
    valid = ((opcode == Opcode::SExt || opcode == Opcode::ZExt) && source.bits() < destination.bits()) ||
            (opcode == Opcode::Trunc && source.bits() > destination.bits());
  }
  valid |= opcode == Opcode::SIToFP && source.isInteger() && destination.kind() == TypeKind::Double;
  valid |= opcode == Opcode::FPToSI && source.kind() == TypeKind::Double && destination.isInteger();
  require(valid, "invalid cast types or opcode");
  return emit(destination, opcode, {&value});
}
Instruction& Builder::floatingCompare(FloatPredicate predicate, Value& left, Value& right) {
  require(left.type().kind() == TypeKind::Double && &left.type() == &right.type(), "floating comparison type mismatch");
  require(predicate >= FloatPredicate::OEQ && predicate <= FloatPredicate::UNO, "invalid floating predicate");
  return emit(left.type().context().intType(1), Opcode::FCmp, {&left, &right}, static_cast<Predicate>(predicate));
}
Instruction& Builder::floatingNegate(Value& value) {
  require(value.type().kind() == TypeKind::Double, "fneg requires double");
  return emit(value.type(), Opcode::FNeg, {&value});
}
Instruction& Builder::select(Value& condition, Value& yes, Value& no) {
  require(condition.type().isInteger() && condition.type().bits() == 1 &&
          &yes.type() == &no.type() && yes.type().isValueType(), "invalid select types");
  return emit(yes.type(), Opcode::Select, {&condition, &yes, &no});
}
Instruction& Builder::pointerOffset(Value& address, const Type& element, Value& index) {
  require(address.type().kind() == TypeKind::Pointer && element.isStorable() && index.type().isInteger(), "invalid pointer offset");
  return emit(element.context().pointerType(), Opcode::PointerOffset, {&address, &index}, Predicate::EQ, &element);
}
Instruction& Builder::indirectCall(Value& callee, const Type& result,
                                  const std::vector<const Type*>& parameters,
                                  const std::vector<Value*>& arguments) {
  require(callee.type().kind() == TypeKind::Pointer && (result.isVoid() || result.isValueType()), "invalid indirect call type");
  require(parameters.size() == arguments.size(), "indirect call arity mismatch");
  std::vector<Value*> operands{&callee};
  for (std::size_t i = 0; i < parameters.size(); ++i) {
    require(parameters[i] && arguments[i] && parameters[i] == &arguments[i]->type(), "indirect argument type mismatch");
    operands.push_back(arguments[i]);
  }
  // Signature is encoded as a struct of parameter types; result is instruction type.
  const Type* signature = parameters.empty() ? nullptr : &result.context().structureType(parameters);
  return emit(result, Opcode::IndirectCall, operands, Predicate::EQ, signature);
}

Instruction& Builder::compare(Predicate predicate, Value& left, Value& right) {
  require(predicate >= Predicate::EQ && predicate <= Predicate::UGE, "invalid integer comparison predicate");
  require(&left.type() == &right.type(), "comparison requires matching types");
  require(left.type().isInteger() ||
              (left.type().kind() == TypeKind::Pointer &&
               (predicate == Predicate::EQ || predicate == Predicate::NE)),
          "unsupported comparison operands");
  return emit(block_->type().context().intType(1), Opcode::ICmp, {&left, &right}, predicate);
}
Instruction& Builder::phi(const Type& type) {
  require(type.isValueType(), "phi requires a first-class type");
  require(std::all_of(block_->instructions().begin(), block_->instructions().end(),
                      [](const auto& instruction) { return instruction->opcode() == Opcode::Phi; }),
          "phi instructions must precede non-phi instructions");
  return emit(type, Opcode::Phi, {});
}
Instruction& Builder::allocate(const Type& type) {
  sameContext(type, block_->type().context());
  require(type.isStorable(), "alloca requires a storable element type");
  return emit(block_->type().context().pointerType(), Opcode::Alloca, {}, Predicate::EQ, &type);
}
Instruction& Builder::addressElement(Value& address, const Type& source, const std::vector<unsigned>& path) {
  sameContext(source, block_->type().context());
  require(source.isStorable() && address.type().kind() == TypeKind::Pointer, "invalid GEP base type");
  const Type* element = &source;
  for (unsigned index : path) {
    require(element->isAggregate() && index < element->elementCount(), "GEP index outside aggregate");
    element = &element->elementType(index);
  }
  if (address.kind() == ValueKind::Instruction) {
    const auto& base = static_cast<const Instruction&>(address);
    require(base.opcode() != Opcode::Alloca || base.memoryType() == &source, "GEP source type mismatch");
    require(base.opcode() != Opcode::GEP || base.indexedType() == &source, "nested GEP source mismatch");
  }
  auto& context = source.context();
  std::vector<Value*> operands{&address, &context.integer(context.intType(32), 0)};
  for (unsigned index : path) operands.push_back(&context.integer(context.intType(32), index));
  return emit(context.pointerType(), Opcode::GEP, operands, Predicate::EQ, &source);
}
Instruction& Builder::load(const Type& type, Value& address, bool is_volatile) {
  require(type.isValueType(), "load requires a first-class result type");
  require(address.type().kind() == TypeKind::Pointer, "load requires a pointer address");
  if (address.kind() == ValueKind::GlobalVariable)
    require(&static_cast<const GlobalVariable&>(address).valueType() == &type, "global load type mismatch");
  if (address.kind() == ValueKind::Instruction) {
    const auto& definition = static_cast<const Instruction&>(address);
    require(definition.opcode() != Opcode::Alloca || definition.memoryType() == &type,
            "direct scalar stack load must match allocated type");
    require(definition.opcode() != Opcode::GEP || definition.indexedType() == &type,
            "GEP load must match element type");
  }
  return emit(type, Opcode::Load, {&address}, Predicate::EQ, &type, is_volatile);
}
Instruction& Builder::store(Value& value, Value& address, bool is_volatile) {
  require(value.type().isValueType(), "store requires a first-class value");
  require(address.type().kind() == TypeKind::Pointer, "store requires a pointer address");
  if (address.kind() == ValueKind::GlobalVariable) {
    const auto& global = static_cast<const GlobalVariable&>(address);
    require(!global.isConstant() && &global.valueType() == &value.type(), "invalid global store");
  }
  if (address.kind() == ValueKind::Instruction) {
    const auto& definition = static_cast<const Instruction&>(address);
    require(definition.opcode() != Opcode::Alloca || definition.memoryType() == &value.type(),
            "direct scalar stack store must match allocated type");
    require(definition.opcode() != Opcode::GEP || definition.indexedType() == &value.type(),
            "GEP store must match element type");
  }
  return emit(block_->type().context().voidType(), Opcode::Store, {&value, &address},
              Predicate::EQ, &value.type(), is_volatile);
}
Instruction& Builder::call(Function& function, const std::vector<Value*>& arguments) {
  require(&function.module() == &block_->function().module(), "callee belongs to another module");
  require(arguments.size() == function.arguments().size(), "wrong number of call arguments");
  std::vector<Value*> operands{&function};
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    require(arguments[i] && &arguments[i]->type() == &function.argument(i).type(),
            "call argument type mismatch");
    operands.push_back(arguments[i]);
  }
  auto& instruction=emit(function.returnType(), Opcode::Call, operands);instruction.setCallABI(function);return instruction;
}
Instruction& Builder::branch(BasicBlock& destination) {
  require(&destination.function() == &block_->function(), "branch leaves its function");
  return emit(block_->type().context().voidType(), Opcode::Br, {&destination});
}
Instruction& Builder::conditionalBranch(Value& condition, BasicBlock& yes, BasicBlock& no) {
  require(condition.type().isInteger() && condition.type().bits() == 1,
          "branch condition must be i1");
  require(&yes.function() == &block_->function() && &no.function() == &block_->function(),
          "branch leaves its function");
  return emit(block_->type().context().voidType(), Opcode::CondBr, {&condition, &yes, &no});
}
Instruction& Builder::ret(Value& value) {
  require(value.type().isValueType() && &value.type() == &block_->function().returnType(),
          "return value type mismatch");
  return emit(block_->type().context().voidType(), Opcode::Ret, {&value});
}
Instruction& Builder::retVoid() {
  require(block_->function().returnType().isVoid(), "non-void function requires a return value");
  return emit(block_->type().context().voidType(), Opcode::Ret, {});
}
Instruction& Builder::unreachable() {
  return emit(block_->type().context().voidType(), Opcode::Unreachable, {});
}
Instruction& Builder::clone(const Instruction& source, const std::vector<Value*>& operands) {
  require(!source.isTerminator() && source.opcode() != Opcode::Phi, "cannot clone phi or terminator here");
  require(operands.size() == source.operandCount(), "cloned operand count mismatch");
  auto& instruction = emit(source.type(), source.opcode(), operands, source.predicate(), source.memoryType(), source.isVolatile());
  instruction.copySourceMetadata(source); return instruction;
}

} // namespace nvc::ir
