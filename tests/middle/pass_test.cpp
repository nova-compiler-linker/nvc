#include "nvc/ir/Printer.h"
#include "nvc/ir/Verifier.h"
#include "nvc/middle/Dominators.h"
#include "nvc/middle/PassManager.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace {
using namespace nvc::ir;
using namespace nvc::middle;

void check(bool condition, const char* text, int line) {
  if (!condition) throw std::runtime_error("line " + std::to_string(line) + ": " + text);
}
#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)
template <class Exception = std::invalid_argument, class Callable> void rejects(Callable&& callable) {
  bool rejected = false;
  try { callable(); } catch (const Exception&) { rejected = true; }
  CHECK(rejected);
}
void valid(const Module& module) {
  const auto errors = verify(module);
  if (!errors.empty()) throw std::runtime_error(errors.front().message);
}
struct Fixture {
  Context context;
  Module module{context, "pass-test", {"x86_64-unknown-unknown", ""}};
  const Type& i1() { return context.intType(1); }
  const Type& i32() { return context.intType(32); }
  ConstantInt& number(std::uint64_t value) { return context.integer(i32(), value); }
};
PipelineResult promote(Module& module) {
  PassManager pipeline;
  pipeline.add("-verify");
  pipeline.add("domtree");
  pipeline.add("mem2reg");
  pipeline.add("verify");
  return pipeline.run(module);
}
std::size_t count(const Function& function, Opcode opcode) {
  std::size_t result = 0;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions()) result += instruction->opcode() == opcode;
  return result;
}

// Independent, test-only scalar interpreter. Models IR bit arithmetic, not Nova lowering.
std::uint64_t execute(const Function& function, const std::vector<std::uint64_t>& arguments) {
  CHECK(arguments.size() == function.arguments().size());
  std::map<const Value*, std::uint64_t> values;
  std::map<const Value*, std::uint64_t> memory;
  auto mask = [](const Type& type) {
    CHECK(type.isInteger());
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
      CHECK(found);
    }
    for (const auto& phi : phis) values[phi.first] = phi.second;
    const BasicBlock* next = nullptr;
    for (const auto& pointer : block->instructions()) {
      const auto& instruction = *pointer;
      auto operand = [&](std::size_t i) -> const Value& { return instruction.operand(i); };
      switch (instruction.opcode()) {
      case Opcode::Phi: break;
      case Opcode::Alloca: memory.erase(&instruction); break;
      case Opcode::Load: values[&instruction] = memory.at(&operand(0)); break;
      case Opcode::Store: memory[&operand(1)] = get(operand(0)); break;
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
      case Opcode::Call: throw std::runtime_error("test interpreter does not model external calls");
      case Opcode::Unreachable: throw std::runtime_error("test executed unreachable");
      }
    }
    CHECK(next != nullptr);
    predecessor = block;
    block = next;
  }
  throw std::runtime_error("test interpreter step limit");
}

void memoryAndVerifier() {
  Fixture f;
  auto& function = f.module.addFunction("memory", f.i32(), {&f.i32()});
  Builder builder(function.addBlock());
  auto& slot = builder.allocate(f.i32());
  auto& store = builder.store(function.argument(0), slot);
  auto& load = builder.load(f.i32(), slot);
  builder.ret(load);
  valid(f.module);
  const auto text = print(f.module);
  CHECK(text.find("alloca i32") != std::string::npos);
  CHECK(text.find("store i32 %arg0, ptr %v0") != std::string::npos);
  CHECK(text.find("load i32, ptr %v0") != std::string::npos);
  CHECK(execute(function, {123}) == 123);
  rejects([&] { Builder(*function.blocks()[0]).load(f.context.intType(8), slot); });
  store.setOperand(0, f.context.integer(f.i1(), 1));
  CHECK(!verify(f.module).empty());
  rejects([&] { promote(f.module); });
}

void dominatorsAndInvalidation() {
  Fixture f;
  auto& function = f.module.addFunction("cache", f.i32(), {});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& no = function.addBlock();
  Builder builder(entry);
  auto& branch = builder.branch(yes);
  builder.setInsertPoint(yes);
  auto& ret = builder.ret(f.number(1));
  builder.setInsertPoint(no);
  builder.ret(f.number(2));
  FunctionAnalysisManager analyses(f.module);
  const auto first = analyses.dominatorTree(function);
  CHECK(first->immediateDominator(yes) == &entry);
  CHECK(!first->reachable(no));
  CHECK(first == analyses.dominatorTree(function));
  CHECK(analyses.dominatorBuildCount(function) == 1);
  ret.setOperand(0, f.number(3));
  CHECK(first->fresh());
  CHECK(first == analyses.dominatorTree(function));
  branch.setOperand(0, no);
  CHECK(!first->fresh());
  rejects<std::logic_error>([&] { first->reachable(yes); });
  const auto second = analyses.dominatorTree(function);
  CHECK(second->reachable(no) && !second->reachable(yes));
  CHECK(analyses.dominatorBuildCount(function) == 2);
  analyses.invalidate(function, false);
  CHECK(second != analyses.dominatorTree(function));
  CHECK(analyses.dominatorBuildCount(function) == 3);
}

void straightLine() {
  Fixture f;
  auto& function = f.module.addFunction("straight", f.i32(), {&f.i32(), &f.i32()});
  Builder builder(function.addBlock());
  auto& slot = builder.allocate(f.i32());
  builder.store(function.argument(0), slot);
  auto& old = builder.load(f.i32(), slot);
  auto& sum = builder.add(old, function.argument(1));
  builder.store(sum, slot);
  builder.ret(builder.load(f.i32(), slot));
  const auto before = execute(function, {0xffffffff, 8});
  const auto cfg = function.cfgRevision();
  const auto result = promote(f.module);
  CHECK(result.changed && result.executions[2].promoted_allocas == 1);
  CHECK(count(function, Opcode::Alloca) + count(function, Opcode::Load) + count(function, Opcode::Store) == 0);
  CHECK(count(function, Opcode::Phi) == 0);
  CHECK(function.cfgRevision() == cfg);
  CHECK(execute(function, {0xffffffff, 8}) == before);
  CHECK(!promote(f.module).changed);
}

void diamond(bool dead_predecessor, bool duplicate_edges) {
  Fixture f;
  auto& function = f.module.addFunction("diamond", f.i32(), {&f.i1(), &f.i32(), &f.i32()});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& no = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  auto& slot = builder.allocate(f.i32());
  builder.conditionalBranch(function.argument(0), yes, no);
  builder.setInsertPoint(yes);
  builder.store(function.argument(1), slot);
  builder.branch(merge);
  builder.setInsertPoint(no);
  builder.store(function.argument(2), slot);
  if (duplicate_edges) builder.conditionalBranch(function.argument(0), merge, merge);
  else builder.branch(merge);
  builder.setInsertPoint(merge);
  builder.ret(builder.load(f.i32(), slot));
  if (dead_predecessor) {
    auto& dead = function.addBlock();
    builder.setInsertPoint(dead);
    builder.branch(merge);
  }
  valid(f.module);
  FunctionAnalysisManager analyses(f.module);
  const auto tree = analyses.dominatorTree(function);
  CHECK(tree->immediateDominator(merge) == &entry);
  CHECK(!tree->dominates(yes, merge));
  CHECK(tree->frontier(yes).size() == 1 && tree->frontier(yes)[0] == &merge);
  const auto original = print(f.module);
  const auto result = promote(f.module);
  CHECK(result.changed == !dead_predecessor);
  if (dead_predecessor) CHECK(print(f.module) == original);
  else {
    CHECK(count(function, Opcode::Phi) == 1);
    CHECK(merge.instructions()[0]->operandCount() == (duplicate_edges ? 6 : 4));
    CHECK(count(function, Opcode::Load) == 0);
  }
  for (std::uint64_t flag = 0; flag < 2; ++flag)
    CHECK(execute(function, {flag, 9, 77}) == (flag ? 9 : 77));
}

void loop() {
  Fixture f;
  auto& function = f.module.addFunction("sum", f.i32(), {&f.i32()});
  auto& entry = function.addBlock();
  auto& header = function.addBlock();
  auto& body = function.addBlock();
  auto& exit = function.addBlock();
  Builder builder(entry);
  auto& index = builder.allocate(f.i32());
  auto& total = builder.allocate(f.i32());
  builder.store(f.number(0), index);
  builder.store(f.number(0), total);
  builder.branch(header);
  builder.setInsertPoint(header);
  auto& condition = builder.compare(Predicate::SLT, builder.load(f.i32(), index), function.argument(0));
  builder.conditionalBranch(condition, body, exit);
  builder.setInsertPoint(body);
  auto& value = builder.add(builder.load(f.i32(), total), builder.load(f.i32(), index));
  builder.store(value, total);
  auto& next = builder.add(builder.load(f.i32(), index), f.number(1));
  builder.store(next, index);
  builder.branch(header);
  builder.setInsertPoint(exit);
  builder.ret(builder.load(f.i32(), total));
  std::vector<std::uint64_t> expected;
  for (std::uint64_t n = 0; n < 25; ++n) expected.push_back(execute(function, {n}));
  const auto result = promote(f.module);
  CHECK(result.executions[2].promoted_allocas == 2);
  CHECK(result.executions[2].inserted_phis == 2);
  for (std::uint64_t n = 0; n < 25; ++n) {
    CHECK(execute(function, {n}) == expected[n]);
    CHECK(expected[n] == n * (n ? n - 1 : 0) / 2);
  }
  CHECK(execute(function, {0xffffffff}) == 0);
}

void prunedPhi() {
  Fixture f;
  auto& function = f.module.addFunction("pruned", f.i32(), {&f.i1()});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& no = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  auto& slot = builder.allocate(f.i32());
  builder.conditionalBranch(function.argument(0), yes, no);
  builder.setInsertPoint(yes);
  builder.store(f.number(1), slot);
  builder.branch(merge);
  builder.setInsertPoint(no);
  builder.branch(merge);
  builder.setInsertPoint(merge);
  builder.store(f.number(42), slot); // Incoming value is dead, including on the unwritten path.
  builder.ret(builder.load(f.i32(), slot));
  CHECK(promote(f.module).changed);
  CHECK(count(function, Opcode::Phi) == 0);
  CHECK(execute(function, {0}) == 42 && execute(function, {1}) == 42);
}

void uninitialized() {
  Fixture f;
  auto& function = f.module.addFunction("uninitialized", f.i32(), {&f.i1()});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  auto& slot = builder.allocate(f.i32());
  builder.conditionalBranch(function.argument(0), yes, merge);
  builder.setInsertPoint(yes);
  builder.store(f.number(1), slot);
  builder.branch(merge);
  builder.setInsertPoint(merge);
  builder.ret(builder.load(f.i32(), slot));
  const auto before = print(f.module);
  CHECK(!promote(f.module).changed);
  CHECK(print(f.module) == before);
}

void escapesAndVolatile() {
  for (int mode = 0; mode < 3; ++mode) {
    Fixture f;
    auto& external = f.module.addFunction("escape", f.context.voidType(), {&f.context.pointerType()}, true);
    auto& function = f.module.addFunction("keep", f.i32(), {});
    Builder builder(function.addBlock());
    auto& slot = builder.allocate(f.i32());
    builder.store(f.number(5), slot, mode == 1);
    if (mode == 0) builder.call(external, {&slot});
    builder.ret(builder.load(f.i32(), slot, mode == 2));
    const auto before = print(f.module);
    CHECK(!promote(f.module).changed);
    CHECK(print(f.module) == before);
  }
}

void nonEntryAndUnreachableUses() {
  for (int mode = 0; mode < 2; ++mode) {
    Fixture f;
    auto& function = f.module.addFunction("keep", f.i32(), {});
    auto& entry = function.addBlock();
    auto& other = function.addBlock();
    Builder builder(entry);
    Instruction* slot = nullptr;
    if (mode == 0) {
      builder.branch(other);
      builder.setInsertPoint(other);
      slot = &builder.allocate(f.i32());
    } else {
      slot = &builder.allocate(f.i32());
      builder.store(f.number(0), *slot);
      builder.ret(f.number(0));
      builder.setInsertPoint(other);
    }
    builder.store(f.number(8), *slot);
    builder.ret(builder.load(f.i32(), *slot));
    const auto before = print(f.module);
    CHECK(!promote(f.module).changed);
    CHECK(print(f.module) == before);
  }
}

void unusedSlotKeepsCalls() {
  Fixture f;
  auto& callee = f.module.addFunction("may_have_effects", f.i32(), {}, true);
  auto& function = f.module.addFunction("unused", f.i32(), {});
  Builder builder(function.addBlock());
  auto& slot = builder.allocate(f.i32());
  builder.store(builder.call(callee, {}), slot);
  builder.ret(f.number(0));
  CHECK(promote(f.module).changed);
  CHECK(count(function, Opcode::Call) == 1 && count(function, Opcode::Alloca) == 0);
}

void multipleSlotsAndScalarKinds() {
  Fixture f;
  auto& function = f.module.addFunction("slots", f.i32(), {&f.i32()});
  Builder builder(function.addBlock());
  auto& first = builder.allocate(f.i32());
  auto& second = builder.allocate(f.i32());
  builder.store(function.argument(0), first);
  builder.store(builder.load(f.i32(), first), second);
  builder.ret(builder.load(f.i32(), second));
  for (const auto* type : {&f.context.pointerType(), &f.context.doubleType(), &f.i1()}) {
    auto& scalar = f.module.addFunction("scalar" + std::to_string(f.module.functions().size()), *type, {type});
    builder.setInsertPoint(scalar.addBlock());
    auto& slot = builder.allocate(*type);
    builder.store(scalar.argument(0), slot);
    builder.ret(builder.load(*type, slot));
  }
  CHECK(promote(f.module).executions[2].promoted_allocas == 5);
  CHECK(execute(function, {1234}) == 1234);
  for (const auto& fn : f.module.functions()) CHECK(count(*fn, Opcode::Load) == 0);
}

void retainedRegistryAndInvalidInput() {
  CHECK(PassManager::retainedNames().size() == 36);
  CHECK(std::set<std::string_view>(PassManager::retainedNames().begin(),
                                  PassManager::retainedNames().end()).size() == 36);
  CHECK(PassManager::implementedNames().size() >= 3);
  PassManager manager;
  rejects([&] { manager.add("sroa"); });
  rejects([&] { manager.add("not-a-pass"); });
  manager.add("verify");
  Fixture f;
  auto& function = f.module.addFunction("broken", f.i32(), {});
  const auto revision = function.revision();
  rejects([&] { manager.run(f.module); });
  CHECK(function.revision() == revision);
}

void differentialDags() {
  for (std::uint32_t seed = 1; seed <= 24; ++seed) {
    Fixture f;
    auto& function = f.module.addFunction("dag", f.i32(), {&f.i1(), &f.i1(), &f.i1(), &f.i32()});
    std::vector<BasicBlock*> blocks;
    for (int i = 0; i < 8; ++i) blocks.push_back(&function.addBlock());
    Builder builder(*blocks[0]);
    auto& slot = builder.allocate(f.i32());
    builder.store(function.argument(3), slot);
    std::uint32_t state = seed;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
      builder.setInsertPoint(*blocks[i]);
      state = state * 1664525u + 1013904223u;
      if ((state & 3) != 0) {
        auto& value = builder.add(builder.load(f.i32(), slot), f.number((state >> 8) & 15));
        builder.store(value, slot);
      }
      if (i + 1 == blocks.size()) builder.ret(builder.load(f.i32(), slot));
      else if (i + 2 < blocks.size())
        builder.conditionalBranch(function.argument(i % 3), *blocks[i + 1], *blocks[i + 2]);
      else builder.branch(*blocks[i + 1]);
    }
    std::vector<std::vector<std::uint64_t>> inputs;
    std::vector<std::uint64_t> expected;
    for (unsigned flags = 0; flags < 8; ++flags) {
      for (std::uint64_t value : {std::uint64_t{0}, std::uint64_t{17}, std::uint64_t{0xffffffff}}) {
        inputs.push_back({flags & 1u, (flags >> 1) & 1u, (flags >> 2) & 1u, value});
        expected.push_back(execute(function, inputs.back()));
      }
    }
    CHECK(promote(f.module).changed);
    CHECK(count(function, Opcode::Alloca) + count(function, Opcode::Load) + count(function, Opcode::Store) == 0);
    for (std::size_t i = 0; i < inputs.size(); ++i) CHECK(execute(function, inputs[i]) == expected[i]);
  }
}
} // namespace

int main() {
  const std::vector<std::pair<const char*, std::function<void()>>> tests{
      {"scalar memory and verifier", memoryAndVerifier},
      {"dominators and revision invalidation", dominatorsAndInvalidation},
      {"straight-line promotion", straightLine},
      {"diamond phi", [] { diamond(false, false); }},
      {"duplicate-edge phi", [] { diamond(false, true); }},
      {"dead predecessor preserves slot", [] { diamond(true, false); }},
      {"loop induction and accumulator phis", loop},
      {"pruned phi placement", prunedPhi},
      {"uninitialized paths preserved", uninitialized},
      {"escaped and volatile slots preserved", escapesAndVolatile},
      {"nonentry and unreachable uses preserved", nonEntryAndUnreachableUses},
      {"dead stores preserve calls", unusedSlotKeepsCalls},
      {"dependent slots and scalar kinds", multipleSlotsAndScalarKinds},
      {"registry and invalid pipeline input", retainedRegistryAndInvalidInput},
      {"24 differential CFGs and 576 inputs", differentialDags},
  };
  std::size_t passed = 0;
  for (const auto& test : tests) {
    try {
      test.second();
      ++passed;
    } catch (const std::exception& error) {
      std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
      return 1;
    }
  }
  std::cout << passed << " middle-end analysis/pass tests passed\n";
}
