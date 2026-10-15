#include "nvc/middle/ScalarOptimization.h"
#include "nvc/middle/DeadCode.h"
#include <algorithm>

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
std::size_t reassociateExpressions(Function& function) {
  std::map<const Value*, std::size_t> ranks;
  for (const auto& argument : function.arguments()) ranks[argument.get()] = ranks.size();
  std::vector<Instruction*> instructions;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions()) {
      ranks[instruction.get()] = ranks.size(); instructions.push_back(instruction.get());
    }
  std::size_t rewrites = 0;
  for (auto* root : instructions) {
    const auto opcode = root->opcode();
    if ((opcode != Opcode::Add && opcode != Opcode::Mul) || root->uses().empty()) continue;
    if (root->uses().size() == 1 && root->uses()[0]->user().opcode() == opcode) continue;
    std::vector<Value*> work{root}, terms;
    std::uint64_t accumulated = opcode == Opcode::Add ? 0 : 1;
    bool has_constant = false;
    while (!work.empty()) {
      auto* value = work.back(); work.pop_back();
      if (const auto* number = constant(*value)) {
        has_constant = true;
        if (opcode == Opcode::Add) accumulated += number->bits(); else accumulated *= number->bits();
      } else if (value->kind() == ValueKind::Instruction &&
                 static_cast<Instruction*>(value)->opcode() == opcode &&
                 (value == root || value->uses().size() == 1)) {
        auto& instruction = *static_cast<Instruction*>(value);
        work.push_back(&instruction.operand(1)); work.push_back(&instruction.operand(0));
      } else terms.push_back(value);
    }
    auto rank = [&](const Value* value) { return ranks.emplace(value, ranks.size()).first->second; };
    for (auto* term : terms) rank(term);
    std::stable_sort(terms.begin(), terms.end(), [&](const auto* a, const auto* b) { return rank(a) < rank(b); });
    auto& number = root->type().context().integer(root->type(), accumulated);
    if (opcode == Opcode::Mul && has_constant && number.bits() == 0) terms.clear();
    if (terms.empty() || (has_constant && number.bits() != (opcode == Opcode::Add ? 0u : 1u))) terms.push_back(&number);
    Value* chain = root;
    bool matches = true;
    for (std::size_t i = terms.size(); i > 1; --i) {
      if (chain->kind() != ValueKind::Instruction) { matches = false; break; }
      auto& node = static_cast<Instruction&>(*chain);
      if (node.opcode() != opcode || &node.operand(1) != terms[i - 1]) { matches = false; break; }
      chain = &node.operand(0);
    }
    if (matches && chain == terms[0]) continue;
    Value* replacement = terms[0];
    for (std::size_t i = 1; i < terms.size(); ++i)
      replacement = &root->block().cloneBefore(*root, *root, {replacement, terms[i]});
    root->replaceAllUsesWith(*replacement); root->block().erase(*root); ++rewrites;
  }
  return rewrites + eliminateDeadCode(function);
}
} // namespace nvc::middle
