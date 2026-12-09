#include "nvc/ir/Verifier.h"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace nvc::ir {
namespace {
using Code = VerificationCode;
using Diagnostics = std::vector<VerificationDiagnostic>;

void verifyFunction(const Function& function, Diagnostics& diagnostics) {
  if (function.isDeclaration()) return;
  const auto& blocks = function.blocks();
  auto report = [&](Code code, std::string message, const BasicBlock* block = nullptr,
                    const Instruction* instruction = nullptr) {
    diagnostics.push_back({code, std::move(message), &function, block, instruction});
  };
  if (blocks.empty()) {
    report(Code::EmptyDefinition, "function definition has no entry block");
    return;
  }

  const auto count = blocks.size();
  std::unordered_map<const BasicBlock*, std::size_t> indices;
  std::unordered_map<const Instruction*, std::size_t> positions;
  indices.reserve(count);
  std::size_t position_count = 0;
  for (const auto& block : blocks) position_count += block->instructions().size();
  positions.reserve(position_count);
  std::vector<std::vector<std::size_t>> predecessors(count), successors(count);
  for (std::size_t b = 0; b < count; ++b) {
    indices[blocks[b].get()] = b;
    for (std::size_t i = 0; i < blocks[b]->instructions().size(); ++i)
      positions[blocks[b]->instructions()[i].get()] = i;
  }

  for (std::size_t b = 0; b < count; ++b) {
    const auto& block = *blocks[b];
    const auto& instructions = block.instructions();
    if (!block.terminated()) report(Code::MissingTerminator, "block has no final terminator", &block);
    bool seen_non_phi = false;
    for (std::size_t i = 0; i < instructions.size(); ++i) {
      const auto& instruction = *instructions[i];
      auto error = [&](Code code, const char* text) { report(code, text, &block, &instruction); };
      auto arity = [&](std::size_t required) {
        if (instruction.operandCount() == required) return true;
        error(Code::OperandShape, "wrong operand count");
        return false;
      };
      auto branchTo = [&](const Value& value) {
        if (value.kind() != ValueKind::BasicBlock) {
          error(Code::OperandShape, "branch target is not a basic block");
          return;
        }
        auto found = indices.find(static_cast<const BasicBlock*>(&value));
        if (found == indices.end()) {
          error(Code::ForeignValue, "branch target belongs to another function");
          return;
        }
        successors[b].push_back(found->second);
        predecessors[found->second].push_back(b);
      };
      if (instruction.isTerminator() && i + 1 != instructions.size())
        error(Code::TerminatorPosition, "terminator must be the final instruction");
      if (instruction.opcode() == Opcode::Phi) {
        if (seen_non_phi) error(Code::InvalidPhi, "phi must precede ordinary instructions");
      } else {
        seen_non_phi = true;
      }
      if (instruction.isTerminator() && !instruction.type().isVoid())
        error(Code::TypeMismatch, "terminator must have void type");

      switch (instruction.opcode()) {
      case Opcode::Add:
      case Opcode::Sub:
      case Opcode::Mul:
      case Opcode::SDiv: case Opcode::SRem: case Opcode::And: case Opcode::Or: case Opcode::Xor:
        if (arity(2) && (!instruction.type().isInteger() ||
                         &instruction.operand(0).type() != &instruction.type() ||
                         &instruction.operand(1).type() != &instruction.type()))
          error(Code::TypeMismatch, "arithmetic operand types do not match the result");
        break;
      case Opcode::FAdd: case Opcode::FSub: case Opcode::FMul: case Opcode::FDiv:
        if (arity(2) && (instruction.type().kind() != TypeKind::Double ||
            &instruction.operand(0).type() != &instruction.type() || &instruction.operand(1).type() != &instruction.type()))
          error(Code::TypeMismatch, "floating binary operand type mismatch");
        break;
      case Opcode::FNeg:
        if (arity(1) && (instruction.type().kind() != TypeKind::Double || &instruction.operand(0).type() != &instruction.type()))
          error(Code::TypeMismatch, "invalid floating negation type");
        break;
      case Opcode::FCmp:
        if (arity(2) && (instruction.operand(0).type().kind() != TypeKind::Double ||
            &instruction.operand(0).type() != &instruction.operand(1).type() ||
            !instruction.type().isInteger() || instruction.type().bits() != 1 ||
            instruction.floatPredicate() > FloatPredicate::UNO))
          error(Code::TypeMismatch, "invalid floating comparison types");
        break;
      case Opcode::SExt: case Opcode::ZExt: case Opcode::Trunc: case Opcode::SIToFP: case Opcode::FPToSI:
        if (arity(1)) {
          const auto& from = instruction.operand(0).type(); const auto& to = instruction.type();
          const auto op = instruction.opcode();
          bool valid = from.isInteger() && to.isInteger() &&
            ((op == Opcode::Trunc && from.bits() > to.bits()) ||
             ((op == Opcode::SExt || op == Opcode::ZExt) && from.bits() < to.bits()));
          valid |= op == Opcode::SIToFP && from.isInteger() && to.kind() == TypeKind::Double;
          valid |= op == Opcode::FPToSI && from.kind() == TypeKind::Double && to.isInteger();
          if (!valid) error(Code::TypeMismatch, "invalid cast types");
        }
        break;
      case Opcode::Select:
        if (arity(3) && (!instruction.operand(0).type().isInteger() || instruction.operand(0).type().bits() != 1 ||
            !instruction.type().isValueType() || &instruction.operand(1).type() != &instruction.type() ||
            &instruction.operand(2).type() != &instruction.type())) error(Code::TypeMismatch, "invalid select types");
        break;
      case Opcode::PointerOffset:
        if (arity(2) && (instruction.type().kind() != TypeKind::Pointer || instruction.operand(0).type().kind() != TypeKind::Pointer ||
            !instruction.operand(1).type().isInteger() || !instruction.memoryType() || !instruction.memoryType()->isStorable() ||
            &instruction.memoryType()->context() != &function.type().context()))
          error(Code::TypeMismatch, "invalid dynamic pointer offset");
        break;
      case Opcode::IndirectCall: {
        const auto count = instruction.operandCount();
        const auto* signature = instruction.memoryType();
        if (count == 0 || instruction.operand(0).type().kind() != TypeKind::Pointer ||
            (!instruction.type().isVoid() && !instruction.type().isValueType()) ||
            (signature ? signature->kind() != TypeKind::Structure || signature->elementCount() != count-1 : count != 1)) {
          error(Code::OperandShape, "invalid indirect call signature"); break;
        }
        if (signature) for (std::size_t a = 1; a < count; ++a)
          if (&signature->elementType(a-1) != &instruction.operand(a).type())
            error(Code::TypeMismatch, "indirect call argument type mismatch");
        break;
      }
      case Opcode::ICmp:
        if (arity(2)) {
          const auto& type = instruction.operand(0).type();
          const bool pointer_eq = type.kind() == TypeKind::Pointer &&
              (instruction.predicate() == Predicate::EQ || instruction.predicate() == Predicate::NE);
          if (instruction.predicate() < Predicate::EQ || instruction.predicate() > Predicate::UGE || &type != &instruction.operand(1).type() || (!type.isInteger() && !pointer_eq) ||
              !instruction.type().isInteger() || instruction.type().bits() != 1)
            error(Code::TypeMismatch, "invalid comparison types");
        }
        break;
      case Opcode::Phi:
        if (!instruction.type().isValueType() || instruction.operandCount() == 0 ||
            instruction.operandCount() % 2 != 0)
          error(Code::InvalidPhi, "phi requires a first-class type and incoming value/block pairs");
        break;
      case Opcode::Alloca:
        if (arity(0) && (instruction.type().kind() != TypeKind::Pointer ||
                         !instruction.memoryType() || !instruction.memoryType()->isStorable() ||
                         &instruction.memoryType()->context() != &function.type().context() ||
                         instruction.isVolatile()))
          error(Code::TypeMismatch, "invalid scalar alloca type");
        break;
      case Opcode::GEP:
        if (instruction.type().kind() != TypeKind::Pointer || !instruction.indexedType() ||
            &instruction.memoryType()->context() != &function.type().context() || instruction.isVolatile()) {
          error(Code::TypeMismatch, "invalid constant aggregate GEP");
        } else if (instruction.operand(0).kind() == ValueKind::Instruction) {
          const auto& base = static_cast<const Instruction&>(instruction.operand(0));
          if ((base.opcode() == Opcode::Alloca && base.memoryType() != instruction.memoryType()) ||
              (base.opcode() == Opcode::GEP && base.indexedType() != instruction.memoryType()))
            error(Code::TypeMismatch, "GEP source does not match addressed type");
        }
        break;
      case Opcode::Load:
      case Opcode::Store: {
        const bool load = instruction.opcode() == Opcode::Load;
        if (!arity(load ? 1 : 2)) break;
        const auto& address = instruction.operand(load ? 0 : 1);
        const auto& value_type = load ? instruction.type() : instruction.operand(0).type();
        if (address.type().kind() != TypeKind::Pointer || !value_type.isValueType() ||
            instruction.memoryType() != &value_type || (!load && !instruction.type().isVoid()))
          error(Code::TypeMismatch, "invalid scalar memory access type");
        if (address.kind() == ValueKind::Instruction) {
          const auto& allocation = static_cast<const Instruction&>(address);
          if (allocation.opcode() == Opcode::Alloca && allocation.memoryType() != &value_type)
            error(Code::TypeMismatch, "direct scalar stack access does not match allocated type");
          if (allocation.opcode() == Opcode::GEP && allocation.indexedType() != &value_type)
            error(Code::TypeMismatch, "GEP access does not match indexed type");
        }
        if (address.kind() == ValueKind::GlobalVariable) {
          const auto& global = static_cast<const GlobalVariable&>(address);
          if (&global.valueType() != &value_type || (!load && global.isConstant()))
            error(Code::TypeMismatch, "invalid direct global memory access");
        }
        break;
      }
      case Opcode::Call:
        if (instruction.operandCount() == 0 || instruction.operand(0).kind() != ValueKind::Function) {
          error(Code::OperandShape, "direct call requires a function operand");
        } else {
          const auto& callee = static_cast<const Function&>(instruction.operand(0));
          if(instruction.returnZeroExtend()!=callee.returnZeroExtend())error(Code::TypeMismatch,"call result extension attribute mismatch");
          if (&callee.returnType() != &instruction.type() ||
              instruction.operandCount() != callee.arguments().size() + 1) {
            error(Code::TypeMismatch, "call signature does not match callee");
          } else {
            for (std::size_t a = 0; a < callee.arguments().size(); ++a)
              if (instruction.argumentZeroExtend(a)!=callee.argument(a).zeroExtend() || &instruction.operand(a + 1).type() != &callee.argument(a).type())
                error(Code::TypeMismatch, "call argument type does not match callee");
          }
        }
        break;
      case Opcode::Br:
        if (arity(1)) branchTo(instruction.operand(0));
        break;
      case Opcode::CondBr:
        if (arity(3)) {
          const auto& type = instruction.operand(0).type();
          if (!type.isInteger() || type.bits() != 1)
            error(Code::TypeMismatch, "branch condition is not i1");
          branchTo(instruction.operand(1));
          branchTo(instruction.operand(2));
        }
        break;
      case Opcode::Ret:
        if (function.returnType().isVoid()) {
          arity(0);
        } else if (arity(1) && &instruction.operand(0).type() != &function.returnType()) {
          error(Code::TypeMismatch, "return type does not match function result");
        }
        break;
      case Opcode::Unreachable:
        arity(0);
        break;
      }

      for (std::size_t o = 0; o < instruction.operandCount(); ++o) {
        const auto& value = instruction.operand(o);
        bool foreign = &value.type().context() != &function.type().context();
        switch (value.kind()) {
        case ValueKind::Argument:
          foreign |= &static_cast<const Argument&>(value).function() != &function;
          break;
        case ValueKind::Instruction:
          foreign |= positions.count(static_cast<const Instruction*>(&value)) == 0;
          break;
        case ValueKind::BasicBlock:
          foreign |= indices.count(static_cast<const BasicBlock*>(&value)) == 0;
          break;
        case ValueKind::Function:
          foreign |= &static_cast<const Function&>(value).module() != &function.module();
          break;
        case ValueKind::GlobalVariable:
          foreign |= &static_cast<const GlobalVariable&>(value).module() != &function.module();
          break;
        case ValueKind::DataConstant:
          foreign |= &static_cast<const DataConstant&>(value).module() != &function.module();
          break;
        case ValueKind::ConstantFloat:
        case ValueKind::NullPointer:
        case ValueKind::ConstantInt:
          break;
        }
        if (foreign) error(Code::ForeignValue, "operand is outside its allowed context/function/module");
      }
    }
  }
  if (!predecessors[0].empty())
    report(Code::EntryPredecessor, "entry block must not have predecessors", blocks[0].get());

  std::vector<bool> reachable(count, false);
  std::vector<std::size_t> work{0};
  while (!work.empty()) {
    const auto block = work.back();
    work.pop_back();
    if (reachable[block]) continue;
    reachable[block] = true;
    for (const auto next : successors[block]) work.push_back(next);
  }
  constexpr std::size_t invalid = static_cast<std::size_t>(-1);
  std::vector<std::size_t> rpo;
  rpo.reserve(count);
  {
    std::vector<bool> visited(count, false);
    std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
    visited[0] = true;
    while (!stack.empty()) {
      auto& [block, next] = stack.back();
      if (next < successors[block].size()) {
        const auto successor = successors[block][next++];
        if (!visited[successor]) {
          visited[successor] = true;
          stack.push_back({successor, 0});
        }
      } else {
        rpo.push_back(block);
        stack.pop_back();
      }
    }
    std::reverse(rpo.begin(), rpo.end());
  }
  std::vector<std::size_t> rpo_number(count, invalid);
  for (std::size_t i = 0; i < rpo.size(); ++i) rpo_number[rpo[i]] = i;
  std::vector<std::size_t> idom(count, invalid);
  idom[0] = 0;
  auto intersect = [&](std::size_t a, std::size_t b) {
    while (a != b) {
      while (rpo_number[a] > rpo_number[b]) {
        if (idom[a] == invalid) return b;
        a = idom[a];
      }
      while (rpo_number[b] > rpo_number[a]) {
        if (idom[b] == invalid) return a;
        b = idom[b];
      }
    }
    return a;
  };
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t i = 1; i < rpo.size(); ++i) {
      const auto b = rpo[i];
      std::size_t next = invalid;
      for (const auto predecessor : predecessors[b]) {
        if (!reachable[predecessor] || idom[predecessor] == invalid) continue;
        next = next == invalid ? predecessor : intersect(predecessor, next);
      }
      if (next != invalid && idom[b] != next) {
        idom[b] = next;
        changed = true;
      }
    }
  }
  std::vector<std::size_t> preorder(count, 0), postorder(count, 0);
  {
    std::vector<std::vector<std::size_t>> children(count);
    for (std::size_t b = 1; b < count; ++b)
      if (reachable[b] && idom[b] != invalid) children[idom[b]].push_back(b);
    std::size_t clock = 0;
    std::vector<std::pair<std::size_t, bool>> stack{{0, false}};
    while (!stack.empty()) {
      const auto [b, exiting] = stack.back();
      stack.pop_back();
      if (exiting) {
        postorder[b] = ++clock;
      } else {
        preorder[b] = ++clock;
        stack.push_back({b, true});
        for (auto child = children[b].rbegin(); child != children[b].rend(); ++child)
          stack.push_back({*child, false});
      }
    }
  }
  auto dominates = [&](std::size_t definition, std::size_t use) {
    if (!reachable[use]) return true;
    if (!reachable[definition] || idom[definition] == invalid) return false;
    return preorder[definition] <= preorder[use] && postorder[use] <= postorder[definition];
  };

  for (std::size_t b = 0; b < count; ++b) {
    const auto& block = *blocks[b];
    for (std::size_t i = 0; i < block.instructions().size(); ++i) {
      const auto& instruction = *block.instructions()[i];
      auto error = [&](Code code, const char* text) { report(code, text, &block, &instruction); };
      auto checkDefinition = [&](const Value& value, std::size_t use_block, std::size_t use_position) {
        if (value.kind() != ValueKind::Instruction || !reachable[use_block]) return;
        const auto* definition = static_cast<const Instruction*>(&value);
        auto position = positions.find(definition);
        auto owner = indices.find(&definition->block());
        if (position == positions.end() || owner == indices.end()) return; // Reported above.
        if (!dominates(owner->second, use_block) ||
            (owner->second == use_block && position->second >= use_position))
          error(Code::NotDominated, "instruction definition does not dominate this use");
      };
      if (instruction.opcode() != Opcode::Phi) {
        for (std::size_t o = 0; o < instruction.operandCount(); ++o)
          checkDefinition(instruction.operand(o), b, i);
        continue;
      }
      std::unordered_multiset<std::size_t> expected(predecessors[b].begin(), predecessors[b].end()), incoming;
      std::unordered_map<std::size_t, const Value*> edge_values;
      for (std::size_t o = 0; o + 1 < instruction.operandCount(); o += 2) {
        const auto& value = instruction.operand(o);
        const auto& predecessor = instruction.operand(o + 1);
        if (&value.type() != &instruction.type()) error(Code::TypeMismatch, "phi value type mismatch");
        if (predecessor.kind() != ValueKind::BasicBlock) {
          error(Code::InvalidPhi, "phi predecessor is not a basic block");
          continue;
        }
        auto found = indices.find(static_cast<const BasicBlock*>(&predecessor));
        if (found == indices.end()) continue;
        incoming.insert(found->second);
        auto prior = edge_values.emplace(found->second, &value);
        if (!prior.second && prior.first->second != &value)
          error(Code::InvalidPhi, "duplicate predecessor edges must carry the same phi value");
        checkDefinition(value, found->second, blocks[found->second]->instructions().size());
      }
      if (incoming != expected) error(Code::InvalidPhi, "phi incoming edges do not match CFG predecessors");
    }
  }
}
} // namespace

std::vector<VerificationDiagnostic> verify(const Module& module) {
  Diagnostics diagnostics;
  std::unordered_set<const Instruction*> instructions;
  // Context constants are shared and are not owned by any module container;
  // they are the only operand values that need an extra reverse-edge visit.
  std::unordered_set<const Value*> external_values;
  std::vector<const Use*> operand_uses;
  std::vector<const Use*> reverse_uses;
  std::size_t instruction_count = 0;
  for (const auto& function : module.functions())
    for (const auto& block : function->blocks()) instruction_count += block->instructions().size();
  instructions.reserve(instruction_count);
  operand_uses.reserve(instruction_count * 2);
  reverse_uses.reserve(instruction_count * 2);
  for (const auto& function : module.functions()) {
    for (const auto& block : function->blocks()) {
      for (const auto& instruction : block->instructions()) {
        instructions.insert(instruction.get());
        for (std::size_t o = 0; o < instruction->operandCount(); ++o) {
          const auto& use = instruction->operandUse(o);
          const auto kind = use.value()->kind();
          if (kind == ValueKind::ConstantInt || kind == ValueKind::ConstantFloat ||
              kind == ValueKind::NullPointer || kind == ValueKind::DataConstant)
            external_values.insert(use.value());
          operand_uses.push_back(&use);
          if (&use.user() != instruction.get())
            diagnostics.push_back({Code::UseDefMismatch, "operand has an inconsistent reverse use edge",
                                   function.get(), block.get(), instruction.get()});
        }
      }
    }
    verifyFunction(*function, diagnostics);
  }
  auto checkValue = [&](const Value* value) {
    for (const auto* use : value->uses()) {
      const auto& user = use->user();
      if (instructions.count(&user) == 0) {
        // Context constants may be shared by multiple modules.
        if (value->kind() != ValueKind::ConstantInt && value->kind() != ValueKind::ConstantFloat && value->kind() != ValueKind::NullPointer)
          diagnostics.push_back({Code::ForeignValue, "module-local value has a user in another module"});
        continue;
      }
      reverse_uses.push_back(use);
    }
  };
  for (const auto& global : module.globals()) checkValue(global.get());
  for (const auto& function : module.functions()) {
    checkValue(function.get());
    for (const auto& argument : function->arguments()) checkValue(argument.get());
    for (const auto& block : function->blocks()) checkValue(block.get());
  }
  for (const auto* instruction : instructions) checkValue(instruction);
  for (const auto* value : external_values) checkValue(value);
  std::sort(operand_uses.begin(), operand_uses.end());
  std::sort(reverse_uses.begin(), reverse_uses.end());
  if (operand_uses != reverse_uses)
    diagnostics.push_back({Code::UseDefMismatch, "operand/reverse use edges are inconsistent"});
  return diagnostics;
}

} // namespace nvc::ir
