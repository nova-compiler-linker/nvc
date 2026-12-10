#include "nvc/ir/Printer.h"
#include "nvc/ir/Verifier.h"

#include <map>
#include <iomanip>
#include <sstream>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace nvc::ir {
namespace {
std::string quote(const std::string& text) {
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string result = "\"";
  for (unsigned char byte : text) {
    if (byte >= 32 && byte <= 126 && byte != '"' && byte != '\\') {
      result += static_cast<char>(byte);
    } else {
      result += '\\';
      result += hex[byte >> 4];
      result += hex[byte & 15];
    }
  }
  return result + '"';
}

std::string typeText(const Type& type) {
  switch (type.kind()) {
  case TypeKind::Void: return "void";
  case TypeKind::Integer: return "i" + std::to_string(type.bits());
  case TypeKind::Double: return "double";
  case TypeKind::Pointer: return "ptr";
  case TypeKind::Label: return "label";
  case TypeKind::Array:
    return "[" + std::to_string(type.elementCount()) + " x " + typeText(type.elementType(0)) + "]";
  case TypeKind::Structure: {
    std::string result = "{ ";
    for (std::size_t i = 0; i < type.elementCount(); ++i) {
      if (i) result += ", ";
      result += typeText(type.elementType(i));
    }
    return result + " }";
  }
  }
  throw std::logic_error("unknown IR type");
}

std::string integerText(const ConstantInt& constant) {
  const auto width = constant.type().bits();
  const auto bits = constant.bits();
  if (width == 1 || (bits & (std::uint64_t{1} << (width - 1))) == 0)
    return std::to_string(bits);
  // Unsigned arithmetic avoids signed overflow, including INT64_MIN.
  const auto magnitude = width == 64 ? std::uint64_t{0} - bits
                                     : (std::uint64_t{1} << width) - bits;
  return "-" + std::to_string(magnitude);
}

const char* predicateText(Predicate predicate) {
  switch (predicate) {
  case Predicate::EQ: return "eq";
  case Predicate::NE: return "ne";
  case Predicate::SLT: return "slt";
  case Predicate::SLE: return "sle";
  case Predicate::SGT: return "sgt";
  case Predicate::SGE: return "sge";
  case Predicate::ULT: return "ult";
  case Predicate::ULE: return "ule";
  case Predicate::UGT: return "ugt";
  case Predicate::UGE: return "uge";
  }
  throw std::logic_error("unknown comparison predicate");
}

class FunctionPrinter {
public:
  FunctionPrinter(std::ostream& output, const Function& function) : output_(output) {
    std::unordered_set<std::string> reserved;
    auto reserve = [&](const Value& value) { if (!value.localName().empty()) reserved.insert(value.localName()); };
    for (const auto& argument : function.arguments()) reserve(*argument);
    for (const auto& block : function.blocks()) {
      reserve(*block); for (const auto& instruction : block->instructions()) reserve(*instruction);
    }
    auto assign = [&](const Value& value, std::string fallback) {
      if (!value.localName().empty()) { names_[&value] = "%" + quote(value.localName()); return; }
      const auto base = fallback; unsigned suffix = 0;
      while (reserved.count(fallback)) fallback = base + "." + std::to_string(++suffix);
      reserved.insert(fallback); names_[&value] = "%" + fallback;
    };
    for (const auto& argument : function.arguments())
      assign(*argument, "arg" + std::to_string(argument->index()));
    std::size_t block_index = 0, value_index = 0;
    for (const auto& block : function.blocks()) {
      assign(*block, "bb" + std::to_string(block_index++));
      for (const auto& instruction : block->instructions())
        if (!instruction->type().isVoid())
          assign(*instruction, "v" + std::to_string(value_index++));
    }
  }

  const std::string& reference(const Value& value) {
    if (value.kind() == ValueKind::ConstantInt)
      return cached(value, integerText(static_cast<const ConstantInt&>(value)));
    if (value.kind() == ValueKind::NullPointer) {
      static const std::string null = "null";
      return null;
    }
    if (value.kind() == ValueKind::ConstantFloat) {
      std::ostringstream text;
      text << "0x" << std::hex << std::uppercase << std::setw(16) << std::setfill('0')
           << static_cast<const ConstantFloat&>(value).bits();
      return cached(value, text.str());
    }
    if (value.kind() == ValueKind::DataConstant)
      return cached(value, "@" + quote(static_cast<const DataConstant&>(value).name()));
    if (value.kind() == ValueKind::Function)
      return cached(value, "@" + quote(static_cast<const Function&>(value).name()));
    if (value.kind() == ValueKind::GlobalVariable)
      return cached(value, "@" + quote(static_cast<const GlobalVariable&>(value).name()));
    return names_.at(&value);
  }
  const std::string& typeName(const Type& type) {
    auto found = type_names_.find(&type);
    if (found != type_names_.end()) return found->second;
    auto result = type_names_.emplace(&type, typeText(type));
    return result.first->second;
  }
  std::string typed(const Value& value) { return typeName(value.type()) + " " + reference(value); }

  void instruction(const Instruction& instruction) {
    output_ << "  ";
    if (!instruction.type().isVoid()) output_ << reference(instruction) << " = ";
    auto operand = [&](std::size_t i) -> const Value& { return instruction.operand(i); };
    switch (instruction.opcode()) {
    case Opcode::Add:
    case Opcode::Sub:
    case Opcode::Mul: {
      const char* op = instruction.opcode() == Opcode::Add ? "add" :
                       instruction.opcode() == Opcode::Sub ? "sub" : "mul";
      output_ << op << " " << typed(operand(0)) << ", " << reference(operand(1));
      break;
    }
    case Opcode::SDiv: case Opcode::SRem: case Opcode::And: case Opcode::Or: case Opcode::Xor:
    case Opcode::FAdd: case Opcode::FSub: case Opcode::FMul: case Opcode::FDiv: {
      const char* op = instruction.opcode() == Opcode::SDiv ? "sdiv" : instruction.opcode() == Opcode::SRem ? "srem" :
        instruction.opcode() == Opcode::And ? "and" : instruction.opcode() == Opcode::Or ? "or" :
        instruction.opcode() == Opcode::Xor ? "xor" : instruction.opcode() == Opcode::FAdd ? "fadd" :
        instruction.opcode() == Opcode::FSub ? "fsub" : instruction.opcode() == Opcode::FMul ? "fmul" : "fdiv";
      output_ << op << " " << typed(operand(0)) << ", " << reference(operand(1)); break;
    }
    case Opcode::FNeg: output_ << "fneg " << typed(operand(0)); break;
    case Opcode::FCmp: {
      static const char* predicates[] = {"oeq", "une", "olt", "ole", "ogt", "oge", "ord", "uno"};
      output_ << "fcmp " << predicates[static_cast<unsigned>(instruction.floatPredicate())] << " "
              << typed(operand(0)) << ", " << reference(operand(1)); break;
    }
    case Opcode::SExt: case Opcode::ZExt: case Opcode::Trunc: case Opcode::SIToFP: case Opcode::FPToSI: {
      const char* op = instruction.opcode() == Opcode::SExt ? "sext" : instruction.opcode() == Opcode::ZExt ? "zext" :
        instruction.opcode() == Opcode::Trunc ? "trunc" : instruction.opcode() == Opcode::SIToFP ? "sitofp" : "fptosi";
      output_ << op << " " << typed(operand(0)) << " to " << typeName(instruction.type()); break;
    }
    case Opcode::Select:
      output_ << "select " << typed(operand(0)) << ", " << typed(operand(1)) << ", " << typed(operand(2)); break;
    case Opcode::PointerOffset:
      output_ << "getelementptr " << typeName(*instruction.memoryType()) << ", " << typed(operand(0)) << ", " << typed(operand(1)); break;
    case Opcode::ICmp:
      output_ << "icmp " << predicateText(instruction.predicate()) << " "
              << typed(operand(0)) << ", " << reference(operand(1));
      break;
    case Opcode::Phi:
      output_ << "phi " << typeName(instruction.type()) << " ";
      for (std::size_t i = 0; i < instruction.operandCount(); i += 2) {
        if (i) output_ << ", ";
        output_ << "[ " << reference(operand(i)) << ", " << reference(operand(i + 1)) << " ]";
      }
      break;
    case Opcode::Alloca:
      output_ << "alloca " << typeName(*instruction.memoryType());
      break;
    case Opcode::Load:
      output_ << "load " << (instruction.isVolatile() ? "volatile " : "")
              << typeName(instruction.type()) << ", " << typed(operand(0));
      break;
    case Opcode::GEP:
      output_ << "getelementptr " << typeName(*instruction.memoryType()) << ", " << typed(operand(0));
      for (std::size_t i = 1; i < instruction.operandCount(); ++i) output_ << ", " << typed(operand(i));
      break;
    case Opcode::Store:
      output_ << "store " << (instruction.isVolatile() ? "volatile " : "")
              << typed(operand(0)) << ", " << typed(operand(1));
      break;
    case Opcode::Call:
    case Opcode::IndirectCall:
      output_ << "call " << (instruction.returnZeroExtend() ? "zeroext " : "") << typeName(instruction.type()) << " " << reference(operand(0)) << "(";
      for (std::size_t i = 1; i < instruction.operandCount(); ++i) {
        if (i > 1) output_ << ", ";
        output_ << typeName(operand(i).type()) << (instruction.argumentZeroExtend(i-1) ? " zeroext " : " ") << reference(operand(i));
      }
      output_ << ")";
      break;
    case Opcode::Br:
      output_ << "br " << typed(operand(0));
      break;
    case Opcode::CondBr:
      output_ << "br " << typed(operand(0)) << ", " << typed(operand(1)) << ", " << typed(operand(2));
      break;
    case Opcode::Ret:
      output_ << "ret " << (instruction.operandCount() ? typed(operand(0)) : "void");
      break;
    case Opcode::Unreachable:
      output_ << "unreachable";
      break;
    }
    if (instruction.alignment()) output_ << ", align " << instruction.alignment();
    if (instruction.sourceLocation()) {
      const auto& location = *instruction.sourceLocation();
      output_ << " ; source " << quote(location.file) << ":" << location.line << ":" << location.column;
    }
    output_ << "\n";
  }

private:
  std::ostream& output_;
  std::unordered_map<const Value*, std::string> names_;
  std::unordered_map<const Value*, std::string> references_;
  std::unordered_map<const Type*, std::string> type_names_;

  const std::string& cached(const Value& value, std::string text) {
    return references_.emplace(&value, std::move(text)).first->second;
  }
};
} // namespace

std::string print(const Module& module, bool verify_first) {
  if (verify_first) {
    const auto diagnostics = verify(module);
    if (!diagnostics.empty())
      throw std::invalid_argument("cannot print invalid IR: " + diagnostics.front().message);
  }
  std::ostringstream output;
  output << "source_filename = " << quote(module.name()) << "\n";
  if (!module.target().data_layout.empty())
    output << "target datalayout = " << quote(module.target().data_layout) << "\n";
  if (!module.target().triple.empty())
    output << "target triple = " << quote(module.target().triple) << "\n";
  for (const auto& data : module.dataConstants()) {
    output << "\n@" << quote(data->name()) << " = private " << (data->isConstant() ? "unnamed_addr constant " : "global ");
    if (data->relocations().empty()) output << '[' << data->bytes().size() << " x i8] c" << quote(data->bytes());
    else {
      std::vector<std::string> types, values; std::size_t begin = 0;
      auto segment = [&](std::size_t end) {
        auto bytes = data->bytes().substr(begin, end-begin); auto type = "["+std::to_string(bytes.size())+" x i8]";
        types.push_back(type); values.push_back(type+" c"+quote(bytes));
      };
      for (const auto& relocation : data->relocations()) {
        segment(relocation.offset); types.push_back("ptr");
        if (relocation.target->kind() == ValueKind::DataConstant)
          values.push_back("ptr @"+quote(static_cast<const DataConstant&>(*relocation.target).name()));
        else
          values.push_back("ptr @"+quote(static_cast<const Function&>(*relocation.target).name()));
        begin=relocation.offset+8;
      }
      segment(data->bytes().size()); output << "<{ ";
      for(std::size_t i=0;i<types.size();++i) { if(i)output<<", "; output<<types[i]; }
      output << " }> <{ ";
      for(std::size_t i=0;i<values.size();++i) { if(i)output<<", "; output<<values[i]; }
      output << " }>";
    }
    output << ", align 8\n";
  }
  for (const auto& global : module.globals()) {
    output << "\n@" << quote(global->name()) << " = ";
    if (!global->hasInitializer()) { output << "external " << (global->isConstant() ? "constant " : "global ") << typeText(global->valueType()) << "\n"; continue; }
    output << (global->linkage() == Linkage::Internal ? "internal " : "")
           << (global->unnamedAddress() ? "unnamed_addr " : "")
           << (global->isConstant() ? "constant " : "global ") << typeText(global->valueType()) << " ";
    if (global->stringInitializer()) {
      output << "{ ptr @" << quote(global->stringInitializer()->name()) << ", ";
      if (global->pointerPairSecond()) output << "ptr @" << quote(global->pointerPairSecond()->name());
      else output << "i64 " << global->stringLength();
      output << " }";
    }
    else if (global->scalarInitializer()) {
      const auto& value = *global->scalarInitializer();
      if (value.kind() == ValueKind::NullPointer) output << "null";
      else {
        std::ostringstream bits; bits << "0x" << std::hex << std::uppercase << std::setw(16) << std::setfill('0') << static_cast<const ConstantFloat&>(value).bits(); output << bits.str();
      }
    } else output << integerText(module.context().integer(global->valueType(), global->initializerBits()));
    output << "\n";
  }

  for (const auto& function : module.functions()) {
    const bool declaration = function->isDeclaration();
    output << "\n" << (declaration ? "declare " : "define ")
           << (function->linkage() == Linkage::Internal ? "internal " : "")
           << (function->returnZeroExtend() ? "zeroext " : "") << typeText(function->returnType()) << " @" << quote(function->name()) << "(";
    if (declaration) {
      for (std::size_t i = 0; i < function->arguments().size(); ++i) {
        if (i) output << ", ";
        output << typeText(function->argument(i).type()) << (function->argument(i).zeroExtend() ? " zeroext" : "");
      }
      output << ")\n";
      continue;
    }
    FunctionPrinter printer(output, *function);
    for (std::size_t i = 0; i < function->arguments().size(); ++i) {
      if (i) output << ", ";
      output << typeText(function->argument(i).type()) << (function->argument(i).zeroExtend() ? " zeroext" : "");
      output << " " << printer.reference(function->argument(i));
    }
    output << ")";
    const auto attributes = function->attributes();
    switch (attributes.memory) {
    case MemoryEffects::None: output << " memory(none)"; break;
    case MemoryEffects::ReadOnly: output << " memory(read)"; break;
    case MemoryEffects::WriteOnly: output << " memory(write)"; break;
    case MemoryEffects::Unknown: break;
    }
    if (attributes.no_recurse) output << " norecurse";
    output << " {\n";
    for (const auto& block : function->blocks()) {
      output << printer.reference(*block).substr(1) << ":\n";
      for (const auto& instruction : block->instructions()) printer.instruction(*instruction);
    }
    output << "}\n";
  }
  return output.str();
}

} // namespace nvc::ir
