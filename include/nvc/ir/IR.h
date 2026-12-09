#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nvc::ir {

class Context;
class Module;
class Function;
class BasicBlock;
class Instruction;
class Use;
class DataConstant;
using DebugId = std::uint64_t;
enum class DebugRecordKind { CompileUnit, Subprogram, Variable, Type };
struct DebugRecord {
  DebugId id;
  DebugRecordKind kind;
  std::string name;
  std::vector<DebugId> references;
};
struct SourceLocation {
  std::string file;
  unsigned line = 0, column = 0;
};

enum class TypeKind { Void, Integer, Double, Pointer, Label, Array, Structure };

class Type final {
public:
  TypeKind kind() const noexcept { return kind_; }
  unsigned bits() const noexcept { return bits_; }
  Context& context() const noexcept { return context_; }
  bool isInteger() const noexcept { return kind_ == TypeKind::Integer; }
  bool isVoid() const noexcept { return kind_ == TypeKind::Void; }
  bool isFirstClass() const noexcept;
  bool isValueType() const noexcept { return isFirstClass() || isAggregate(); }
  bool isAggregate() const noexcept { return kind_ == TypeKind::Array || kind_ == TypeKind::Structure; }
  bool isStorable() const noexcept { return isFirstClass() || isAggregate(); }
  std::size_t elementCount() const noexcept { return count_; }
  const Type& elementType(std::size_t index) const;

private:
  friend class Context;
  Type(Context& context, TypeKind kind, unsigned bits = 0);
  Context& context_;
  TypeKind kind_;
  unsigned bits_;
  std::size_t count_ = 0;
  std::vector<const Type*> elements_;
};

enum class ValueKind { ConstantInt, Argument, Function, BasicBlock, Instruction, GlobalVariable, ConstantFloat, NullPointer, DataConstant };

class Value {
public:
  virtual ~Value();
  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;
  const Type& type() const noexcept { return type_; }
  ValueKind kind() const noexcept { return kind_; }
  const std::string& localName() const noexcept { return local_name_; }
  bool setLocalName(std::string name);
  const std::vector<Use*>& uses() const noexcept { return uses_; }
  void replaceAllUsesWith(Value& replacement);

protected:
  Value(const Type& type, ValueKind kind);

private:
  friend class Use;
  void addUse(Use& use);
  void removeUse(Use& use) noexcept;
  const Type& type_;
  ValueKind kind_;
  std::vector<Use*> uses_;
  std::string local_name_;
};

class Use final {
public:
  ~Use();
  Use(const Use&) = delete;
  Use& operator=(const Use&) = delete;
  Value* value() const noexcept { return value_; }
  Instruction& user() const noexcept { return user_; }

private:
  friend class Instruction;
  friend class Value;
  Use(Instruction& user, Value& value);
  void set(Value* value);
  Instruction& user_;
  Value* value_ = nullptr;
};

class ConstantInt final : public Value {
public:
  std::uint64_t bits() const noexcept { return bits_; }

private:
  friend class Context;
  ConstantInt(const Type& type, std::uint64_t bits);
  std::uint64_t bits_;
};

class ConstantFloat final : public Value {
public:
  std::uint64_t bits() const noexcept { return bits_; }
private:
  friend class Context;
  ConstantFloat(const Type& type, std::uint64_t bits) : Value(type, ValueKind::ConstantFloat), bits_(bits) {}
  std::uint64_t bits_;
};
class NullPointer final : public Value {
private:
  friend class Context;
  explicit NullPointer(const Type& type) : Value(type, ValueKind::NullPointer) {}
};

class Context final {
public:
  Context();
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
  const Type& voidType() const noexcept { return void_; }
  const Type& doubleType() const noexcept { return double_; }
  const Type& pointerType() const noexcept { return pointer_; }
  const Type& labelType() const noexcept { return label_; }
  const Type& intType(unsigned bits);
  const Type& arrayType(const Type& element, std::size_t count);
  const Type& structureType(const std::vector<const Type*>& elements);
  ConstantInt& integer(const Type& type, std::uint64_t bits);
  ConstantFloat& floating(std::uint64_t binary64_bits);
  NullPointer& nullPointer() noexcept { return null_; }

private:
  Type void_, double_, pointer_, label_;
  NullPointer null_;
  std::map<std::uint64_t, std::unique_ptr<ConstantFloat>> floats_;
  std::map<unsigned, std::unique_ptr<Type>> integers_;
  std::vector<std::unique_ptr<Type>> aggregates_;
  std::map<std::pair<unsigned, std::uint64_t>, std::unique_ptr<ConstantInt>> constants_;
};

class Argument final : public Value {
public:
  Function& function() const noexcept { return function_; }
  std::size_t index() const noexcept { return index_; }
  bool zeroExtend() const noexcept { return zero_extend_; }
  void setZeroExtend(bool value);

private:
  friend class Function;
  Argument(const Type& type, Function& function, std::size_t index);
  Function& function_;
  std::size_t index_;
  bool zero_extend_ = false;
};

enum class Opcode { Add, Sub, Mul, ICmp, Phi, Alloca, GEP, Load, Store, Call, Br, CondBr, Ret, Unreachable,
  SDiv, SRem, And, Or, Xor, FAdd, FSub, FMul, FDiv, FNeg, FCmp,
  SExt, ZExt, Trunc, SIToFP, FPToSI, Select, PointerOffset, IndirectCall };
enum class FloatPredicate { OEQ, UNE, OLT, OLE, OGT, OGE, ORD, UNO };
enum class Predicate { EQ, NE, SLT, SLE, SGT, SGE, ULT, ULE, UGT, UGE };

class Instruction final : public Value {
public:
  ~Instruction() override;
  Opcode opcode() const noexcept { return opcode_; }
  Predicate predicate() const noexcept { return predicate_; }
  FloatPredicate floatPredicate() const noexcept { return static_cast<FloatPredicate>(predicate_); }
  bool isCall() const noexcept { return opcode_ == Opcode::Call || opcode_ == Opcode::IndirectCall; }
  bool returnZeroExtend() const noexcept { return call_return_zero_extend_; }
  bool argumentZeroExtend(std::size_t index) const noexcept { return index < call_argument_zero_extend_.size() && call_argument_zero_extend_[index]; }
  void setCallABI(const Function& prototype);
  const Type* memoryType() const noexcept { return memory_type_; }
  bool isVolatile() const noexcept { return volatile_; }
  unsigned alignment() const noexcept { return alignment_; }
  void setAlignment(unsigned alignment);
  // Constant, zero-base aggregate GEP subset; null means malformed or not GEP.
  const Type* indexedType() const noexcept;
  const std::optional<SourceLocation>& sourceLocation() const noexcept { return source_location_; }
  void setSourceLocation(SourceLocation location);
  const std::vector<DebugId>& debugReferences() const noexcept { return debug_references_; }
  void setDebugReferences(std::vector<DebugId> references);
  BasicBlock& block() const noexcept { return block_; }
  bool isTerminator() const noexcept;
  std::size_t operandCount() const noexcept { return operands_.size(); }
  Value& operand(std::size_t index) const;
  const Use& operandUse(std::size_t index) const;
  // Generic mutation may temporarily invalidate IR; verify before consumption.
  void setOperand(std::size_t index, Value& value);
  void addIncoming(Value& value, BasicBlock& predecessor);
  void setIncoming(const std::vector<std::pair<Value*, BasicBlock*>>& incoming);
  void setCallArguments(const std::vector<Value*>& arguments);

private:
  friend class Builder;
  friend class BasicBlock;
  friend class Module;
  friend class Function;
  Instruction(const Type& type, Opcode opcode, BasicBlock& block,
              const std::vector<Value*>& operands, Predicate predicate,
              const Type* memory_type = nullptr, bool is_volatile = false);
  void appendOperand(Value& value);
  void dropReferences() noexcept;
  void copySourceMetadata(const Instruction& source);
  Opcode opcode_;
  Predicate predicate_;
  BasicBlock& block_;
  const Type* memory_type_;
  bool volatile_;
  unsigned alignment_ = 0;
  bool call_return_zero_extend_ = false;
  std::vector<bool> call_argument_zero_extend_;
  std::vector<std::unique_ptr<Use>> operands_;
  std::optional<SourceLocation> source_location_;
  std::vector<DebugId> debug_references_;
};

class BasicBlock final : public Value {
public:
  Function& function() const noexcept { return function_; }
  const std::vector<std::unique_ptr<Instruction>>& instructions() const noexcept {
    return instructions_;
  }
  bool terminated() const noexcept;
  // Inserts after existing phis, including in an already terminated block.
  Instruction& insertPhi(const Type& type);
  Instruction& insertAlloca(const Type& type);
  Instruction& cloneBeforeTerminator(const Instruction& source, const std::vector<Value*>& operands);
  Instruction& cloneBefore(Instruction& position, const Instruction& source, const std::vector<Value*>& operands);
  void erase(Instruction& instruction);

private:
  friend class Function;
  friend class Builder;
  BasicBlock(Function& function);
  Instruction& append(std::unique_ptr<Instruction> instruction);
  Function& function_;
  std::vector<std::unique_ptr<Instruction>> instructions_;
};

enum class Linkage { External, Internal };
class GlobalVariable final : public Value {
public:
  Module& module() const noexcept { return module_; }
  const std::string& name() const noexcept { return name_; }
  const Type& valueType() const noexcept { return value_type_; }
  std::uint64_t initializerBits() const noexcept { return initializer_bits_; }
  const Value* scalarInitializer() const noexcept { return scalar_initializer_; }
  const DataConstant* stringInitializer() const noexcept { return string_initializer_; }
  const DataConstant* pointerPairSecond() const noexcept { return pointer_pair_second_; }
  std::uint64_t stringLength() const noexcept { return string_length_; }
  bool hasInitializer() const noexcept { return has_initializer_; }
  Linkage linkage() const noexcept { return linkage_; }
  bool isConstant() const noexcept { return constant_; }
  bool unnamedAddress() const noexcept { return unnamed_address_; }
  bool setConstant(bool value) noexcept;
  bool setLinkage(Linkage linkage) noexcept;
private:
  friend class Module;
  GlobalVariable(Module& module, std::string name, const Type& type, std::uint64_t bits,
                 bool constant, Linkage linkage, bool unnamed_address);
  Module& module_;
  std::string name_;
  const Type& value_type_;
  std::uint64_t initializer_bits_;
  const Value* scalar_initializer_ = nullptr;
  const DataConstant* string_initializer_ = nullptr;
  const DataConstant* pointer_pair_second_ = nullptr;
  std::uint64_t string_length_ = 0;
  bool has_initializer_ = true;
  bool constant_;
  Linkage linkage_;
  bool unnamed_address_;
};
struct DataRelocation { std::size_t offset; DataConstant* target; };
// Named byte storage with optional pointer relocations; no LLVM dependency.
class DataConstant final : public Value {
public:
  Module& module() const noexcept { return module_; }
  const std::string& name() const noexcept { return name_; }
  const std::string& bytes() const noexcept { return bytes_; }
  const std::vector<DataRelocation>& relocations() const noexcept { return relocations_; }
  bool isConstant() const noexcept { return constant_; }
private:
  friend class Module;
  DataConstant(Module& module, std::string name, std::string bytes, const Type& pointer)
      : Value(pointer, ValueKind::DataConstant), module_(module), name_(std::move(name)), bytes_(std::move(bytes)) {}
  Module& module_;
  std::string name_, bytes_;
  std::vector<DataRelocation> relocations_;
  bool constant_ = true;
};
enum class MemoryEffects { Unknown, None, ReadOnly, WriteOnly };
struct FunctionAttributes {
  MemoryEffects memory = MemoryEffects::Unknown;
  bool no_recurse = false;
};

class Function final : public Value {
public:
  Module& module() const noexcept { return module_; }
  const std::string& name() const noexcept { return name_; }
  const Type& returnType() const noexcept { return return_type_; }
  bool returnZeroExtend() const noexcept { return return_zero_extend_; }
  void setReturnZeroExtend(bool value);
  bool isDeclaration() const noexcept { return declaration_; }
  Linkage linkage() const noexcept { return linkage_; }
  FunctionAttributes attributes() const noexcept;
  bool setLinkage(Linkage linkage);
  bool setInferredAttributes(FunctionAttributes attributes) noexcept;
  std::optional<DebugId> debugInfo() const noexcept { return debug_info_; }
  void setDebugInfo(DebugId id);
  std::uint64_t revision() const noexcept { return revision_; }
  std::uint64_t cfgRevision() const noexcept { return cfg_revision_; }
  const std::vector<std::unique_ptr<Argument>>& arguments() const noexcept {
    return arguments_;
  }
  const std::vector<std::unique_ptr<BasicBlock>>& blocks() const noexcept { return blocks_; }
  Argument& argument(std::size_t index) const;
  BasicBlock& addBlock();
  BasicBlock& addEntryBlock();
  // Erase a closed instruction set, including mutually recursive dead phis.
  // All users of a removed value must also belong to this set.
  void eraseInstructions(const std::vector<Instruction*>& instructions);
  void eraseBlocks(const std::vector<BasicBlock*>& blocks);
  void eraseUnusedArguments(const std::vector<std::size_t>& indices);

private:
  friend class Module;
  friend class Use;
  friend class Argument;
  friend class Builder;
  friend class BasicBlock;
  friend class Instruction;
  friend class Value;
  void noteMutation(bool cfg) noexcept;
  Function(Module& module, std::string name, const Type& result,
           const std::vector<const Type*>& parameters, bool declaration, Linkage linkage);
  Module& module_;
  std::string name_;
  const Type& return_type_;
  bool return_zero_extend_ = false;
  bool declaration_;
  Linkage linkage_;
  FunctionAttributes attributes_;
  std::optional<DebugId> debug_info_;
  std::uint64_t attributes_revision_ = static_cast<std::uint64_t>(-1);
  std::uint64_t revision_ = 0;
  std::uint64_t cfg_revision_ = 0;
  std::vector<std::unique_ptr<Argument>> arguments_;
  std::vector<std::unique_ptr<BasicBlock>> blocks_;
};

struct TargetDescription {
  std::string triple;
  std::string data_layout;
};

// Context must outlive Module. Target configuration is explicit, never host-derived.
class Module final {
public:
  Module(Context& context, std::string name, TargetDescription target);
  ~Module();
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  Context& context() const noexcept { return context_; }
  const std::string& name() const noexcept { return name_; }
  const TargetDescription& target() const noexcept { return target_; }
  std::uint64_t revision() const noexcept { return revision_; }
  const std::vector<std::unique_ptr<Function>>& functions() const noexcept { return functions_; }
  const std::vector<std::unique_ptr<GlobalVariable>>& globals() const noexcept { return globals_; }
  const std::vector<std::unique_ptr<DataConstant>>& dataConstants() const noexcept { return data_; }
  DataConstant& addData(std::string name, std::string bytes);
  DataConstant& addData(std::string name, std::string bytes, std::vector<DataRelocation> relocations, bool constant);
  GlobalVariable& addGlobal(std::string name, const Type& type, std::uint64_t bits,
                            bool constant = false, Linkage linkage = Linkage::External,
                            bool unnamed_address = false);
  GlobalVariable& addScalarGlobal(std::string name, Value& initializer, bool constant, Linkage linkage);
  GlobalVariable& addStringGlobal(std::string name, const Type& type, DataConstant& bytes, bool constant, Linkage linkage);
  GlobalVariable& addPointerPairGlobal(std::string name, const Type& type, DataConstant& first, DataConstant& second, bool constant, Linkage linkage);
  GlobalVariable& addExternalGlobal(std::string name, const Type& type, bool constant);
  void eraseGlobals(const std::vector<GlobalVariable*>& globals);
  DebugId addDebugRecord(DebugRecordKind kind, std::string name, std::vector<DebugId> references = {});
  const DebugRecord& debugRecord(DebugId id) const;
  const std::vector<DebugRecord>& debugRecords() const noexcept { return debug_records_; }
  const std::vector<DebugId>& debugRoots() const noexcept { return debug_roots_; }
  void setDebugReferences(DebugId id, std::vector<DebugId> references);
  void addDebugRoot(DebugId id);
  void eraseDebugRecords(const std::vector<DebugId>& records);
  Function& addFunction(std::string name, const Type& result,
                        const std::vector<const Type*>& parameters,
                        bool declaration = false, Linkage linkage = Linkage::External);
  // Functions must form a closed set of symbol uses; recursion is supported.
  void eraseFunctions(const std::vector<Function*>& functions);

private:
  friend class Function;
  friend class GlobalVariable;
  Context& context_;
  std::string name_;
  TargetDescription target_;
  std::vector<std::unique_ptr<Function>> functions_;
  std::vector<std::unique_ptr<GlobalVariable>> globals_;
  std::vector<std::unique_ptr<DataConstant>> data_;
  // Cross-kind symbol table: function, global and data names share one namespace.
  std::unordered_set<std::string> symbols_;
  std::uint64_t revision_ = 0;
  DebugId next_debug_id_ = 1;
  std::vector<DebugRecord> debug_records_;
  std::vector<DebugId> debug_roots_;
};

class Builder final {
public:
  explicit Builder(BasicBlock& block) : block_(&block) {}
  void setInsertPoint(BasicBlock& block) noexcept { block_ = &block; before_ = nullptr; }
  void setInsertBefore(Instruction& instruction) noexcept { block_ = &instruction.block(); before_ = &instruction; }
  Instruction& add(Value& left, Value& right);
  Instruction& sub(Value& left, Value& right);
  Instruction& mul(Value& left, Value& right);
  // Raw LLVM operations. Language checks must dominate potentially unsafe ops.
  Instruction& binary(Opcode opcode, Value& left, Value& right);
  Instruction& cast(Opcode opcode, Value& value, const Type& destination);
  Instruction& floatingCompare(FloatPredicate predicate, Value& left, Value& right);
  Instruction& floatingNegate(Value& value);
  Instruction& select(Value& condition, Value& yes, Value& no);
  Instruction& pointerOffset(Value& address, const Type& element, Value& index);
  Instruction& indirectCall(Value& callee, const Type& result,
                            const std::vector<const Type*>& parameters,
                            const std::vector<Value*>& arguments);
  Instruction& compare(Predicate predicate, Value& left, Value& right);
  Instruction& phi(const Type& type);
  Instruction& allocate(const Type& type);
  Instruction& addressElement(Value& address, const Type& source, const std::vector<unsigned>& path);
  Instruction& load(const Type& type, Value& address, bool is_volatile = false);
  Instruction& store(Value& value, Value& address, bool is_volatile = false);
  Instruction& call(Function& function, const std::vector<Value*>& arguments);
  Instruction& branch(BasicBlock& destination);
  Instruction& conditionalBranch(Value& condition, BasicBlock& yes, BasicBlock& no);
  Instruction& ret(Value& value);
  Instruction& retVoid();
  Instruction& unreachable();
  // Clone a non-phi, non-terminator operation with explicitly remapped operands.
  Instruction& clone(const Instruction& source, const std::vector<Value*>& operands);

private:
  Instruction& arithmetic(Opcode opcode, Value& left, Value& right);
  Instruction& emit(const Type& type, Opcode opcode, const std::vector<Value*>& operands,
                    Predicate predicate = Predicate::EQ, const Type* memory_type = nullptr,
                    bool is_volatile = false);
  BasicBlock* block_;
  Instruction* before_ = nullptr;
};

} // namespace nvc::ir
