#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/DeadCode.h"

namespace nvc::middle {
using namespace ir;
namespace {
const ConstantInt* constant(const Value& value) {
  return value.kind() == ValueKind::ConstantInt ? &static_cast<const ConstantInt&>(value) : nullptr;
}
bool compareBits(Predicate predicate, std::uint64_t a, std::uint64_t b, unsigned bits) {
  const auto sign = std::uint64_t{1} << (bits - 1);
  switch (predicate) {
  case Predicate::EQ: return a == b; case Predicate::NE: return a != b;
  case Predicate::ULT: return a < b; case Predicate::ULE: return a <= b;
  case Predicate::UGT: return a > b; case Predicate::UGE: return a >= b;
  case Predicate::SLT: return (a ^ sign) < (b ^ sign); case Predicate::SLE: return (a ^ sign) <= (b ^ sign);
  case Predicate::SGT: return (a ^ sign) > (b ^ sign); case Predicate::SGE: return (a ^ sign) >= (b ^ sign);
  }
  return false;
}
}
bool evaluateIntegerComparison(Predicate predicate, std::uint64_t left, std::uint64_t right, unsigned bits) {
  return compareBits(predicate, left, right, bits);
}
Value* simplifyInstruction(Instruction& instruction, bool& changed) {
  auto& context = instruction.type().context();
  const auto opcode = instruction.opcode();
  if (opcode == Opcode::Phi) {
    Value* common = nullptr;
    for (std::size_t i = 0; i < instruction.operandCount(); i += 2) {
      auto& value = instruction.operand(i);
      if (&value == &instruction) continue;
      if (common && common != &value) return nullptr;
      common = &value;
    }
    return common;
  }
  if (opcode == Opcode::GEP && instruction.operandCount() == 2) return &instruction.operand(0);
  if (opcode != Opcode::Add && opcode != Opcode::Sub && opcode != Opcode::Mul && opcode != Opcode::ICmp)
    return nullptr;
  auto* left = &instruction.operand(0); auto* right = &instruction.operand(1);
  const auto* a = constant(*left); const auto* b = constant(*right);
  auto number = [&](std::uint64_t bits) -> Value* { return &context.integer(instruction.type(), bits); };
  if (opcode == Opcode::ICmp) {
    if (a && b) return number(compareBits(instruction.predicate(), a->bits(), b->bits(), left->type().bits()));
    if (left == right) return number(compareBits(instruction.predicate(), 0, 0, 1));
    return nullptr;
  }
  if (a && b) {
    if (opcode == Opcode::Add) return number(a->bits() + b->bits());
    if (opcode == Opcode::Sub) return number(a->bits() - b->bits());
    return number(a->bits() * b->bits());
  }
  if (a && opcode != Opcode::Sub) {
    instruction.setOperand(0, *right); instruction.setOperand(1, *left);
    std::swap(left, right); std::swap(a, b); changed = true;
  }
  if (opcode == Opcode::Sub && left == right) return number(0);
  if (b) {
    if ((opcode == Opcode::Add || opcode == Opcode::Sub) && b->bits() == 0) return left;
    if (opcode == Opcode::Mul && b->bits() == 1) return left;
    if (opcode == Opcode::Mul && b->bits() == 0) return number(0);
    if (left->kind() == ValueKind::Instruction) {
      const auto& inner = static_cast<const Instruction&>(*left);
      if (inner.opcode() == opcode) {
        if (const auto* c = constant(inner.operand(1))) {
          auto& combined = context.integer(instruction.type(), opcode == Opcode::Mul
                                                               ? c->bits() * b->bits() : c->bits() + b->bits());
          instruction.setOperand(0, inner.operand(0)); instruction.setOperand(1, combined); changed = true;
        }
      }
    }
  }
  return nullptr;
}
std::size_t combineInstructions(Function& function) {
  std::size_t rewrites = 0;
  bool progress = true;
  while (progress) {
    progress = false;
    for (const auto& block : function.blocks()) {
      std::vector<Instruction*> instructions;
      for (const auto& instruction : block->instructions()) instructions.push_back(instruction.get());
      for (auto* instruction : instructions) {
        bool changed = false;
        auto* replacement = simplifyInstruction(*instruction, changed);
        if (replacement && replacement != instruction) {
          instruction->replaceAllUsesWith(*replacement); block->erase(*instruction); changed = true;
        }
        if (changed) { progress = true; ++rewrites; }
      }
    }
  }
  return rewrites + eliminateDeadCode(function);
}
} // namespace nvc::middle
