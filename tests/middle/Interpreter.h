#pragma once

#include "nvc/ir/IR.h"
#include <map>
#include <functional>
#include <stdexcept>

namespace nvc::test {
using namespace ir;
inline void require(bool condition) {
  if (!condition) throw std::runtime_error("invalid test interpreter state");
}

// Independent, test-only scalar interpreter. Models IR bit arithmetic, not Nova lowering.
using CallHandler = std::function<std::uint64_t(const Function&, const std::vector<std::uint64_t>&)>;
inline std::uint64_t execute(const Function& function, const std::vector<std::uint64_t>& arguments,
                             const CallHandler& call_handler = {}) {
  require(arguments.size() == function.arguments().size());
  std::map<const Value*, std::uint64_t> values;
  using Location = std::pair<const Value*, std::vector<unsigned>>;
  std::map<const Value*, Location> addresses;
  std::map<const Value*, std::map<std::vector<unsigned>, std::uint64_t>> memory;
  for (const auto& global : function.module().globals()) {
    addresses[global.get()] = {global.get(), {}}; memory[global.get()][{}] = global->initializerBits();
  }
  auto mask = [](const Type& type) {
    require(type.isInteger());
    return type.bits() == 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << type.bits()) - 1;
  };
  for (std::size_t i = 0; i < arguments.size(); ++i)
    values[&function.argument(i)] = arguments[i] & mask(function.argument(i).type());
  auto get = [&](const Value& value) {
    return value.kind() == ValueKind::ConstantInt ? static_cast<const ConstantInt&>(value).bits()
                                                 : values.at(&value);
  };
  const BasicBlock* block = function.blocks().front().get();
  const BasicBlock* predecessor = nullptr;
  for (std::size_t steps = 0; steps < 100000; ++steps) {
    std::vector<std::pair<const Value*, std::uint64_t>> phis;
    for (const auto& instruction : block->instructions()) {
      if (instruction->opcode() != Opcode::Phi) break;
      bool found = false;
      for (std::size_t i = 0; i < instruction->operandCount(); i += 2) {
        if (&instruction->operand(i + 1) == predecessor) {
          phis.emplace_back(instruction.get(), get(instruction->operand(i)));
          found = true;
          break;
        }
      }
      require(found);
    }
    for (const auto& phi : phis) values[phi.first] = phi.second;
    const BasicBlock* next = nullptr;
    for (const auto& pointer : block->instructions()) {
      const auto& instruction = *pointer;
      auto operand = [&](std::size_t i) -> const Value& { return instruction.operand(i); };
      switch (instruction.opcode()) {
      case Opcode::Phi: break;
      case Opcode::Alloca:
        addresses[&instruction] = {&instruction, {}}; memory[&instruction].clear(); break;
      case Opcode::GEP: {
        auto location = addresses.at(&operand(0));
        for (std::size_t i = 2; i < instruction.operandCount(); ++i)
          location.second.push_back(static_cast<unsigned>(get(operand(i))));
        addresses[&instruction] = std::move(location); break;
      }
      case Opcode::Load: {
        const auto& location = addresses.at(&operand(0));
        values[&instruction] = memory.at(location.first).at(location.second); break;
      }
      case Opcode::Store: {
        const auto& location = addresses.at(&operand(1));
        memory[location.first][location.second] = get(operand(0)); break;
      }
      case Opcode::Add:
        values[&instruction] = (get(operand(0)) + get(operand(1))) & mask(instruction.type());
        break;
      case Opcode::Sub:
        values[&instruction] = (get(operand(0)) - get(operand(1))) & mask(instruction.type());
        break;
      case Opcode::Mul:
        values[&instruction] = (get(operand(0)) * get(operand(1))) & mask(instruction.type());
        break;
      case Opcode::ICmp: {
        const auto a = get(operand(0)), b = get(operand(1));
        const auto sign = std::uint64_t{1} << (operand(0).type().bits() - 1);
        bool result = false;
        switch (instruction.predicate()) {
        case Predicate::EQ: result = a == b; break;
        case Predicate::NE: result = a != b; break;
        case Predicate::ULT: result = a < b; break;
        case Predicate::ULE: result = a <= b; break;
        case Predicate::UGT: result = a > b; break;
        case Predicate::UGE: result = a >= b; break;
        case Predicate::SLT: result = (a ^ sign) < (b ^ sign); break;
        case Predicate::SLE: result = (a ^ sign) <= (b ^ sign); break;
        case Predicate::SGT: result = (a ^ sign) > (b ^ sign); break;
        case Predicate::SGE: result = (a ^ sign) >= (b ^ sign); break;
        }
        values[&instruction] = result;
        break;
      }
      case Opcode::Br: next = &static_cast<const BasicBlock&>(operand(0)); break;
      case Opcode::CondBr:
        next = &static_cast<const BasicBlock&>(operand(get(operand(0)) ? 1 : 2));
        break;
      case Opcode::Ret: return instruction.operandCount() ? get(operand(0)) : 0;
      case Opcode::Call: {
        if (!call_handler) throw std::runtime_error("test interpreter does not model external calls");
        std::vector<std::uint64_t> call_arguments;
        for (std::size_t i = 1; i < instruction.operandCount(); ++i) call_arguments.push_back(get(operand(i)));
        const auto returned = call_handler(static_cast<const Function&>(operand(0)), call_arguments);
        if (!instruction.type().isVoid()) values[&instruction] = returned & mask(instruction.type());
        break;
      }
      case Opcode::Unreachable: throw std::runtime_error("test executed unreachable");
      default: throw std::runtime_error("operation outside scalar test interpreter subset");
      }
    }
    require(next != nullptr);
    predecessor = block;
    block = next;
  }
  throw std::runtime_error("test interpreter step limit");
}

} // namespace nvc::test
