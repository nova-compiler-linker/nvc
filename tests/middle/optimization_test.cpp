#include "Interpreter.h"
#include "nvc/ir/Printer.h"
#include "nvc/middle/PassManager.h"
#include "nvc/middle/Dominators.h"
#include "nvc/middle/Loops.h"
#include "nvc/middle/ScalarEvolution.h"
#include "nvc/middle/DependenceAnalysis.h"
#include "nvc/middle/CallGraph.h"

#include <functional>
#include <iostream>

namespace {
using namespace nvc::ir;
using namespace nvc::middle;
using nvc::test::execute;
void check(bool value, int line) {
  if (!value) throw std::runtime_error("check failed at line " + std::to_string(line));
}
#define CHECK(value) check(static_cast<bool>(value), __LINE__)
struct Fixture {
  Context context;
  Module module{context, "optimization-test", {"x86_64-unknown-unknown", ""}};
  const Type& i32 = context.intType(32);
  const Type& i1 = context.intType(1);
  ConstantInt& number(std::uint64_t value) { return context.integer(i32, value); }
};
PipelineResult run(Module& module, const char* name) {
  PassManager manager;
  manager.add(name);
  return manager.run(module);
}
std::size_t count(const Function& function, Opcode opcode) {
  std::size_t result = 0;
  for (const auto& block : function.blocks())
    for (const auto& instruction : block->instructions()) result += instruction->opcode() == opcode;
  return result;
}
void dceChains() {
  Fixture f;
  auto& function = f.module.addFunction("chain", f.i32, {&f.i32});
  Builder b(function.addBlock());
  auto& a = b.add(function.argument(0), f.number(3));
  auto& c = b.mul(a, a);
  b.sub(c, a);
  auto& result = b.add(function.argument(0), f.number(1));
  b.ret(result);
  const auto revision = function.cfgRevision();
  std::vector<std::uint64_t> expected;
  for (auto value : {0u, 1u, 0xffffffffu}) expected.push_back(execute(function, {value}));
  const auto optimized = run(f.module, "dce");
  CHECK(optimized.executions[0].removed_instructions == 3);
  CHECK(count(function, Opcode::Add) == 1);
  CHECK(function.cfgRevision() == revision);
  std::size_t i = 0;
  for (auto value : {0u, 1u, 0xffffffffu}) CHECK(execute(function, {value}) == expected[i++]);
  CHECK(!run(f.module, "dce").changed);
}
void dceEffects() {
  Fixture f;
  auto& callee = f.module.addFunction("unknown", f.i32, {}, true);
  auto& function = f.module.addFunction("effects", f.context.voidType(), {});
  Builder b(function.addBlock());
  auto& dead_slot = b.allocate(f.i32);
  b.load(f.i32, dead_slot);
  auto& slot = b.allocate(f.i32);
  b.store(f.number(42), slot);
  b.load(f.i32, slot, true);
  b.call(callee, {});
  b.retVoid();
  CHECK(run(f.module, "dce").executions[0].removed_instructions == 2);
  CHECK(count(function, Opcode::Call) == 1);
  CHECK(count(function, Opcode::Store) == 1);
  CHECK(count(function, Opcode::Load) == 1);
  CHECK(count(function, Opcode::Alloca) == 1);
}
void dcePreservesLivePhiAndControl() {
  Fixture f;
  auto& fn = f.module.addFunction("branch", f.i32, {&f.i1, &f.i32});
  auto& entry = fn.addBlock(); auto& yes = fn.addBlock();
  auto& no = fn.addBlock(); auto& merge = fn.addBlock();
  Builder b(entry); b.conditionalBranch(fn.argument(0), yes, no);
  b.setInsertPoint(yes); auto& a = b.add(fn.argument(1), f.number(1)); b.branch(merge);
  b.setInsertPoint(no); auto& c = b.sub(fn.argument(1), f.number(1)); b.branch(merge);
  b.setInsertPoint(merge); auto& phi = b.phi(f.i32);
  phi.addIncoming(a, yes); phi.addIncoming(c, no); b.ret(phi);
  const auto text = print(f.module);
  CHECK(!run(f.module, "dce").changed);
  CHECK(print(f.module) == text);
  CHECK(execute(fn, {1, 8}) == 9 && execute(fn, {0, 8}) == 7);
}
void adceDeadCycles() {
  for (bool effects : {false, true}) {
    Fixture f;
    auto& callee = f.module.addFunction("effect", f.context.voidType(), {&f.i32}, true);
    auto& fn = f.module.addFunction("cycle", f.context.voidType(), {});
    auto& entry = fn.addBlock(); auto& loop = fn.addBlock();
    Builder b(entry); b.branch(loop);
    b.setInsertPoint(loop); auto& phi = b.phi(f.i32);
    auto& increment = b.add(phi, f.number(1));
    phi.addIncoming(f.number(0), entry); phi.addIncoming(increment, loop);
    if (effects) b.call(callee, {&increment});
    b.branch(loop);
    CHECK(!run(f.module, "dce").changed);
    const auto cfg = fn.cfgRevision();
    const auto result = run(f.module, "adce");
    CHECK(result.executions[0].removed_instructions == (effects ? 0u : 2u));
    CHECK(fn.blocks().size() == 2 && count(fn, Opcode::Br) == 2);
    CHECK(fn.cfgRevision() == cfg);
    CHECK(count(fn, Opcode::Phi) == (effects ? 1u : 0u));
    CHECK(!run(f.module, "adce").changed);
  }
}
void eraseClosedSetRejectsLiveUsers() {
  Fixture f;
  auto& fn = f.module.addFunction("keep", f.i32, {});
  Builder b(fn.addBlock()); auto& a = b.add(f.number(1), f.number(2)); b.ret(a);
  const auto before = print(f.module);
  bool rejected = false;
  try { fn.eraseInstructions({&a}); } catch (const std::invalid_argument&) { rejected = true; }
  CHECK(rejected && print(f.module) == before);
}
void globalDceVisibilityAndRecursion() {
  Fixture f;
  auto& entry = f.module.addFunction("public", f.i32, {});
  auto& kept = f.module.addFunction("called", f.i32, {}, false, Linkage::Internal);
  auto& self = f.module.addFunction("self", f.i32, {}, false, Linkage::Internal);
  auto& first = f.module.addFunction("first", f.i32, {}, false, Linkage::Internal);
  auto& second = f.module.addFunction("second", f.i32, {}, false, Linkage::Internal);
  Builder b(entry.addBlock()); b.ret(b.call(kept, {}));
  b.setInsertPoint(kept.addBlock()); b.ret(f.number(42));
  b.setInsertPoint(self.addBlock()); b.ret(b.call(self, {}));
  b.setInsertPoint(first.addBlock()); b.ret(b.call(second, {}));
  b.setInsertPoint(second.addBlock()); b.ret(b.call(first, {}));
  CHECK(print(f.module).find("define internal i32") != std::string::npos);
  CHECK(run(f.module, "globaldce").executions[0].removed_functions == 3);
  CHECK(f.module.functions().size() == 2 && kept.uses().size() == 1);
  CHECK(!run(f.module, "globaldce").changed);
}
void globalDceEscapedAddress() {
  Fixture f;
  auto& entry = f.module.addFunction("address", f.context.pointerType(), {});
  auto& exposed = f.module.addFunction("exposed", f.i32, {}, false, Linkage::Internal);
  Builder b(entry.addBlock()); b.ret(exposed);
  b.setInsertPoint(exposed.addBlock()); b.ret(f.number(7));
  CHECK(!run(f.module, "globaldce").changed);
  CHECK(f.module.functions().size() == 2);
}
void stripUnusedPrototypes() {
  Fixture f;
  f.module.addFunction("unused", f.i32, {}, true);
  auto& used = f.module.addFunction("used", f.i32, {}, true);
  auto& definition = f.module.addFunction("definition", f.i32, {});
  Builder b(definition.addBlock()); b.ret(b.call(used, {}));
  CHECK(run(f.module, "strip-dead-prototypes").executions[0].removed_functions == 1);
  CHECK(f.module.functions().size() == 2);
  CHECK(!run(f.module, "strip-dead-prototypes").changed);
}
void dataRelocationKeepsFunctionLive() {
  Fixture f;
  auto& callback = f.module.addFunction("callback", f.i32, {}, true);
  f.module.addData("vtable", std::string(8, '\0'), {{0, &callback}}, true);
  auto& entry = f.module.addFunction("entry", f.i32, {});
  Builder b(entry.addBlock()); b.ret(f.number(0));
  CHECK(!run(f.module, "strip-dead-prototypes").changed);
  CHECK(!run(f.module, "globaldce").changed);
  CHECK(f.module.functions().size() == 2);
  CHECK(print(f.module).find("@\"callback\"") != std::string::npos);
}
void aliasFactsAndInvalidation() {
  Fixture f;
  auto& fn = f.module.addFunction("aliases", f.i32, {&f.context.pointerType(), &f.context.pointerType()});
  Builder b(fn.addBlock());
  auto& a = b.allocate(f.i32); auto& c = b.allocate(f.i32);
  auto& store = b.store(f.number(1), a); b.store(f.number(2), c);
  b.ret(b.load(f.i32, a));
  FunctionAnalysisManager analyses(f.module);
  const auto first = analyses.basicAliasAnalysis(fn);
  CHECK(first->alias(a, a) == AliasResult::MustAlias);
  CHECK(first->alias(a, c) == AliasResult::NoAlias);
  CHECK(first->alias(a, fn.argument(0)) == AliasResult::NoAlias);
  CHECK(first->alias(fn.argument(0), fn.argument(1)) == AliasResult::MayAlias);
  CHECK(first == analyses.basicAliasAnalysis(fn));
  store.setOperand(0, f.number(3));
  CHECK(!first->fresh());
  bool rejected = false;
  try { first->alias(a, c); } catch (const std::logic_error&) { rejected = true; }
  CHECK(rejected);
  CHECK(first != analyses.basicAliasAnalysis(fn));
  CHECK(!run(f.module, "basic-aa").changed);
}
void aliasEscapeIsConservative() {
  Fixture f;
  auto& external = f.module.addFunction("capture", f.context.voidType(), {&f.context.pointerType()}, true);
  auto& fn = f.module.addFunction("capture_test", f.i32, {&f.context.pointerType()});
  Builder b(fn.addBlock()); auto& slot = b.allocate(f.i32);
  b.call(external, {&slot}); b.ret(f.number(0));
  BasicAliasAnalysis analysis(fn);
  CHECK(!analysis.isLocalNonEscaping(slot));
  CHECK(analysis.alias(slot, fn.argument(0)) == AliasResult::MayAlias);
}
void memoryDependenceFacts() {
  Fixture f;
  auto& external = f.module.addFunction("effect", f.context.voidType(), {}, true);
  auto& fn = f.module.addFunction("dependencies", f.i32, {});
  Builder b(fn.addBlock()); auto& a = b.allocate(f.i32); auto& c = b.allocate(f.i32);
  auto& first = b.store(f.number(1), a); b.store(f.number(2), c);
  auto& load = b.load(f.i32, a); auto& again = b.load(f.i32, a);
  auto& write_after_read = b.store(f.number(3), a);
  auto& call = b.call(external, {}); auto& after_call = b.load(f.i32, a);
  auto& vol = b.load(f.i32, c, true); auto& after_volatile = b.load(f.i32, a);
  auto& add = b.add(after_call, after_volatile); b.ret(add);
  FunctionAnalysisManager analyses(f.module); const auto memory = analyses.memoryDependence(fn);
  CHECK(memory->dependency(load).kind == MemoryDependencyKind::Definition);
  CHECK(memory->dependency(load).instruction == &first);
  CHECK(memory->dependency(again).instruction == &load);
  CHECK(memory->dependency(write_after_read).kind == MemoryDependencyKind::Clobber);
  CHECK(memory->dependency(after_call).instruction == &call);
  CHECK(memory->dependency(after_volatile).instruction == &vol);
  CHECK(memory->dependency(add).kind == MemoryDependencyKind::NonMemory);
  CHECK(memory == analyses.memoryDependence(fn));
  first.setOperand(0, f.number(5));
  CHECK(!memory->fresh() && memory != analyses.memoryDependence(fn));
  CHECK(!run(f.module, "memdep").changed);
}
void dseOverwritesAndReads() {
  Fixture f;
  auto& fn = f.module.addFunction("overwrites", f.i32, {&f.i32});
  Builder b(fn.addBlock()); auto& slot = b.allocate(f.i32); auto& other = b.allocate(f.i32);
  b.store(f.number(1), slot); b.store(f.number(2), other);
  b.store(fn.argument(0), slot); auto& read = b.load(f.i32, slot);
  b.store(f.number(3), slot); b.store(f.number(4), slot);
  auto& final_read = b.load(f.i32, slot); auto& result = b.add(read, final_read); b.ret(result);
  std::vector<std::uint64_t> before;
  for (auto input : {0u, 29u, 0xffffffffu}) before.push_back(execute(fn, {input}));
  const auto cfg = fn.cfgRevision();
  CHECK(run(f.module, "dse").executions[0].removed_instructions == 3);
  CHECK(count(fn, Opcode::Store) == 2 && fn.cfgRevision() == cfg);
  std::size_t i = 0;
  for (auto input : {0u, 29u, 0xffffffffu}) CHECK(execute(fn, {input}) == before[i++]);
  CHECK(!run(f.module, "dse").changed);
}
void dseBarriers() {
  for (int mode = 0; mode < 4; ++mode) {
    Fixture f;
    auto& external = f.module.addFunction("unknown", f.context.voidType(), {}, true);
    auto& fn = f.module.addFunction("barrier", f.i32,
                                   {&f.context.pointerType(), &f.context.pointerType()});
    Builder b(fn.addBlock());
    b.store(f.number(1), fn.argument(0), mode == 3);
    if (mode == 0) b.load(f.i32, fn.argument(1));
    if (mode == 1) b.call(external, {});
    if (mode == 2) b.load(f.i32, fn.argument(0), true);
    b.store(f.number(2), fn.argument(0)); b.ret(f.number(0));
    const auto before = print(f.module);
    CHECK(!run(f.module, "dse").changed);
    CHECK(print(f.module) == before);
  }
}
void dseUnreadLocalPreservesEvaluation() {
  Fixture f;
  auto& external = f.module.addFunction("effect", f.i32, {}, true);
  auto& fn = f.module.addFunction("dead_slot", f.i32, {});
  Builder b(fn.addBlock()); auto& slot = b.allocate(f.i32);
  b.store(b.call(external, {}), slot); b.ret(f.number(0));
  CHECK(run(f.module, "dse").executions[0].removed_instructions == 1);
  CHECK(count(fn, Opcode::Call) == 1);
}
void sroaNestedAggregates() {
  Fixture f;
  const auto& array = f.context.arrayType(f.i32, 3);
  const auto& aggregate = f.context.structureType({&f.i32, &array});
  CHECK(&array == &f.context.arrayType(f.i32, 3));
  CHECK(&aggregate == &f.context.structureType({&f.i32, &array}));
  auto& fn = f.module.addFunction("aggregate", f.i32, {&f.i32});
  Builder b(fn.addBlock()); auto& slot = b.allocate(aggregate);
  auto& first = b.addressElement(slot, aggregate, {0});
  auto& nested = b.addressElement(slot, aggregate, {1});
  auto& element = b.addressElement(nested, array, {2});
  auto& same_element = b.addressElement(slot, aggregate, {1, 2});
  b.store(fn.argument(0), first); b.store(f.number(9), element);
  auto& left = b.load(f.i32, first); auto& right = b.load(f.i32, same_element);
  b.ret(b.add(left, right));
  std::vector<std::uint64_t> before;
  for (auto input : {0u, 17u, 0xffffffffu}) before.push_back(execute(fn, {input}));
  CHECK(print(f.module).find("getelementptr { i32, [3 x i32] }") != std::string::npos);
  CHECK(run(f.module, "sroa").executions[0].scalarized_allocas == 1);
  CHECK(count(fn, Opcode::GEP) == 0 && count(fn, Opcode::Alloca) == 2);
  CHECK(!run(f.module, "sroa").changed);
  CHECK(run(f.module, "mem2reg").changed);
  CHECK(count(fn, Opcode::Alloca) == 0);
  std::size_t i = 0;
  for (auto input : {0u, 17u, 0xffffffffu}) CHECK(execute(fn, {input}) == before[i++]);
}
void sroaEscapesVolatileAndInvalidGep() {
  for (bool escape : {false, true}) {
    Fixture f;
    const auto& array = f.context.arrayType(f.i32, 2);
    auto& external = f.module.addFunction("capture", f.context.voidType(), {&f.context.pointerType()}, true);
    auto& fn = f.module.addFunction("keep_object", f.i32, {});
    Builder b(fn.addBlock()); auto& slot = b.allocate(array);
    bool rejected = false;
    try { b.addressElement(slot, array, {2}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    auto& address = b.addressElement(slot, array, {1});
    b.store(f.number(4), address, !escape);
    if (escape) b.call(external, {&address});
    b.ret(b.load(f.i32, address));
    const auto text = print(f.module);
    CHECK(!run(f.module, "sroa").changed && print(f.module) == text);
  }
}
void postdominatorsExitsAndInfiniteRegions() {
  for (int mode = 0; mode < 3; ++mode) {
    Fixture f;
    auto& fn = f.module.addFunction("postdom", f.i32, {&f.i1});
    auto& entry = fn.addBlock(); auto& yes = fn.addBlock(); auto& no = fn.addBlock();
    auto& merge = fn.addBlock();
    Builder b(entry); auto& branch = b.conditionalBranch(fn.argument(0), yes, no);
    b.setInsertPoint(yes); b.branch(merge);
    b.setInsertPoint(no);
    if (mode == 0) b.branch(merge);
    else if (mode == 1) b.ret(f.number(2));
    else b.branch(no);
    b.setInsertPoint(merge); b.ret(f.number(1));
    FunctionAnalysisManager analyses(f.module);
    const auto tree = analyses.postDominatorTree(fn);
    CHECK(tree->postDominates(merge, yes));
    CHECK(tree->immediatePostDominator(yes) == &merge);
    CHECK(tree->postDominates(merge, entry) == (mode == 0));
    CHECK(tree->canReachExit(no) == (mode != 2));
    CHECK(tree == analyses.postDominatorTree(fn));
    branch.setOperand(2, merge);
    CHECK(!tree->fresh() && tree != analyses.postDominatorTree(fn));
    CHECK(!run(f.module, "postdomtree").changed);
  }
}
void naturalLoopNesting() {
  Fixture f;
  auto& fn = f.module.addFunction("nested", f.i32, {&f.i1});
  auto& entry = fn.addBlock(); auto& outer = fn.addBlock(); auto& inner = fn.addBlock();
  auto& body = fn.addBlock(); auto& latch = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); b.branch(outer);
  b.setInsertPoint(outer); b.conditionalBranch(fn.argument(0), inner, exit);
  b.setInsertPoint(inner); b.conditionalBranch(fn.argument(0), body, latch);
  b.setInsertPoint(body); b.branch(inner);
  b.setInsertPoint(latch); auto& backedge = b.branch(outer);
  b.setInsertPoint(exit); b.ret(f.number(0));
  FunctionAnalysisManager analyses(f.module); const auto loops = analyses.loopInfo(fn);
  CHECK(loops->loops().size() == 2);
  const auto* inner_loop = loops->loopFor(body);
  const auto* outer_loop = loops->loopFor(outer);
  CHECK(inner_loop && outer_loop && inner_loop->header == &inner && outer_loop->header == &outer);
  CHECK(inner_loop->depth == 2 && outer_loop->depth == 1);
  CHECK(outer_loop->preheader == &entry && outer_loop->simplified());
  CHECK(!loops->loopFor(exit));
  CHECK(loops == analyses.loopInfo(fn));
  backedge.setOperand(0, exit);
  CHECK(!loops->fresh() && loops != analyses.loopInfo(fn));
  CHECK(!run(f.module, "loops").changed);
}
void naturalLoopSelfAndIrreducible() {
  for (bool irreducible : {false, true}) {
    Fixture f;
    auto& fn = f.module.addFunction("cycles", f.i32, {&f.i1});
    auto& entry = fn.addBlock(); auto& a = fn.addBlock(); auto& c = fn.addBlock(); auto& exit = fn.addBlock();
    Builder b(entry);
    if (irreducible) b.conditionalBranch(fn.argument(0), a, c); else b.branch(a);
    b.setInsertPoint(a); b.conditionalBranch(fn.argument(0), irreducible ? c : a, exit);
    b.setInsertPoint(c); b.branch(a);
    b.setInsertPoint(exit); b.ret(f.number(0));
    FunctionAnalysisManager analyses(f.module); const auto info = analyses.loopInfo(fn);
    CHECK(info->loops().size() == (irreducible ? 0u : 1u));
    if (!irreducible) CHECK(info->loops()[0].blocks.size() == 1);
  }
}
void loopSimplifyEdgesAndPhis() {
  Fixture f;
  auto& fn = f.module.addFunction("canonicalize", f.i32, {&f.i1, &f.i1, &f.i32});
  auto& entry = fn.addBlock(); auto& a = fn.addBlock(); auto& c = fn.addBlock();
  auto& header = fn.addBlock(); auto& body = fn.addBlock();
  auto& left = fn.addBlock(); auto& right = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); b.conditionalBranch(fn.argument(0), a, c);
  b.setInsertPoint(a); b.conditionalBranch(fn.argument(1), header, exit);
  b.setInsertPoint(c); b.branch(header);
  b.setInsertPoint(header); auto& index = b.phi(f.i32);
  index.addIncoming(f.number(0), a); index.addIncoming(f.number(5), c);
  auto& condition = b.compare(Predicate::ULT, index, fn.argument(2)); b.conditionalBranch(condition, body, exit);
  b.setInsertPoint(body); b.conditionalBranch(fn.argument(1), left, right);
  b.setInsertPoint(left); auto& one = b.add(index, f.number(1)); b.branch(header);
  b.setInsertPoint(right); auto& two = b.add(index, f.number(2)); b.branch(header);
  index.addIncoming(one, left); index.addIncoming(two, right);
  b.setInsertPoint(exit); auto& value = b.phi(f.i32);
  value.addIncoming(f.number(99), a); value.addIncoming(index, header); b.ret(value);
  std::vector<std::vector<std::uint64_t>> inputs;
  std::vector<std::uint64_t> before;
  for (unsigned flag = 0; flag < 4; ++flag)
    for (unsigned n = 0; n < 15; ++n) {
      inputs.push_back({flag & 1u, flag >> 1, n}); before.push_back(execute(fn, inputs.back()));
    }
  CHECK(run(f.module, "loop-simplify").executions[0].changed_loops == 3);
  FunctionAnalysisManager analyses(f.module); const auto info = analyses.loopInfo(fn);
  CHECK(info->loops().size() == 1 && info->loops()[0].simplified());
  for (std::size_t i = 0; i < inputs.size(); ++i) CHECK(execute(fn, inputs[i]) == before[i]);
  CHECK(!run(f.module, "loop-simplify").changed);
}
void loopRotateZeroTripAndState() {
  for (bool reverse : {false, true}) {
    Fixture f;
    auto& fn = f.module.addFunction("rotate", f.i32, {&f.i32});
    auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
    Builder b(entry); b.branch(header);
    b.setInsertPoint(header); auto& index = b.phi(f.i32); auto& total = b.phi(f.i32);
    index.addIncoming(f.number(0), entry); total.addIncoming(f.number(0), entry);
    auto& condition = b.compare(reverse ? Predicate::SGE : Predicate::SLT, index, fn.argument(0));
    b.conditionalBranch(condition, reverse ? exit : body, reverse ? body : exit);
    b.setInsertPoint(body); auto& sum = b.add(total, index); auto& inc = b.add(index, f.number(1)); b.branch(header);
    index.addIncoming(inc, body); total.addIncoming(sum, body);
    b.setInsertPoint(exit); auto& returned = b.phi(f.i32); returned.addIncoming(total, header);
    // Both a direct outside use and an existing exit phi must be repaired.
    b.ret(b.add(returned, index));
    std::vector<std::uint64_t> inputs{0xffffffff, 0, 1, 2, 7, 29};
    std::vector<std::uint64_t> before;
    for (auto input : inputs) before.push_back(execute(fn, {input}));
    CHECK(run(f.module, "loop-rotate").executions[0].changed_loops == 1);
    FunctionAnalysisManager analyses(f.module); const auto info = analyses.loopInfo(fn);
    CHECK(info->loops().size() == 1 && info->loops()[0].header == &body && info->loops()[0].blocks.size() == 1);
    for (std::size_t i = 0; i < inputs.size(); ++i) CHECK(execute(fn, {inputs[i]}) == before[i]);
    CHECK(!run(f.module, "loop-rotate").changed);
  }
}
void scalarEvolutionRecurrencesAndBounds() {
  struct Case { unsigned bits; std::uint64_t start, bound, step; Predicate predicate; std::optional<std::uint64_t> count; };
  const std::vector<Case> cases{
      {32, 0, 10, 2, Predicate::ULT, 5}, {32, 5, 2, 1, Predicate::ULT, 0},
      {8, 255, 2, 1, Predicate::SLT, 3}, {8, 250, 255, 10, Predicate::ULT, std::nullopt},
      {64, 0, ~std::uint64_t{0}, 1, Predicate::ULE, std::nullopt},
      {32, 0, 9, 2, Predicate::ULE, 5}};
  for (const auto& item : cases) {
    Fixture f; const auto& type = f.context.intType(item.bits);
    auto constant = [&](std::uint64_t value) -> ConstantInt& { return f.context.integer(type, value); };
    auto& fn = f.module.addFunction("recurrence", type, {});
    auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
    Builder b(entry); b.branch(header);
    b.setInsertPoint(header); auto& phi = b.phi(type); phi.addIncoming(constant(item.start), entry);
    auto& test = b.compare(item.predicate, phi, constant(item.bound)); b.conditionalBranch(test, body, exit);
    b.setInsertPoint(body); auto& update = b.add(phi, constant(item.step)); b.branch(header); phi.addIncoming(update, body);
    b.setInsertPoint(exit); b.ret(phi);
    FunctionAnalysisManager analyses(f.module); const auto scalar = analyses.scalarEvolution(fn);
    const auto* recurrence = scalar->recurrence(phi);
    CHECK(recurrence && recurrence->step_bits == item.step && recurrence->start == &constant(item.start));
    CHECK(scalar->constantTripCount(header) == item.count);
    CHECK(!run(f.module, "scalar-evolution").changed);
    update.setOperand(1, constant(3));
    CHECK(!scalar->fresh() && scalar != analyses.scalarEvolution(fn));
  }
}
void dependenceDirectionsAndLoopCarrying() {
  Fixture f;
  auto& fn = f.module.addFunction("dependence", f.i32, {&f.i1});
  auto& entry = fn.addBlock(); auto& loop = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); auto& a = b.allocate(f.i32); auto& c = b.allocate(f.i32); b.branch(loop);
  b.setInsertPoint(loop); auto& write = b.store(f.number(1), a); auto& read = b.load(f.i32, a);
  auto& other = b.store(f.number(2), c); auto& again = b.store(f.number(3), a);
  b.conditionalBranch(fn.argument(0), loop, exit);
  b.setInsertPoint(exit); b.ret(read);
  FunctionAnalysisManager analyses(f.module); const auto da = analyses.dependenceAnalysis(fn);
  CHECK(da->between(write, read).kind == DependenceKind::Flow);
  CHECK(da->between(write, read).loop_carried_possible);
  CHECK(da->between(read, again).kind == DependenceKind::Anti);
  CHECK(da->between(write, again).kind == DependenceKind::Output);
  CHECK(da->between(other, read).kind == DependenceKind::Independent);
  CHECK(!da->between(other, read).loop_carried_possible);
  CHECK(!run(f.module, "da").changed);
  again.setOperand(0, f.number(7)); CHECK(!da->fresh());
}
void licmInvariantChains() {
  Fixture f;
  auto& fn = f.module.addFunction("invariants", f.i32, {&f.i32, &f.i32});
  auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); b.branch(header);
  b.setInsertPoint(header); auto& index = b.phi(f.i32); auto& total = b.phi(f.i32);
  index.addIncoming(f.number(0), entry); total.addIncoming(f.number(0), entry);
  auto& condition = b.compare(Predicate::ULT, index, fn.argument(0)); b.conditionalBranch(condition, body, exit);
  b.setInsertPoint(body); auto& invariant = b.mul(fn.argument(1), f.number(3));
  auto& chain = b.add(invariant, f.number(1)); auto& sum = b.add(total, chain);
  auto& inc = b.add(index, f.number(1)); b.branch(header);
  index.addIncoming(inc, body); total.addIncoming(sum, body);
  b.setInsertPoint(exit); b.ret(total);
  std::vector<std::vector<std::uint64_t>> inputs{{0, 7}, {1, 7}, {10, 7}, {3, 0xffffffff}};
  std::vector<std::uint64_t> before;
  for (const auto& input : inputs) before.push_back(execute(fn, input));
  const auto cfg = fn.cfgRevision();
  CHECK(run(f.module, "licm").executions[0].hoisted_instructions == 2);
  CHECK(count(fn, Opcode::Mul) == 1 && entry.instructions()[0]->opcode() == Opcode::Mul);
  CHECK(fn.cfgRevision() == cfg);
  for (std::size_t i = 0; i < inputs.size(); ++i) CHECK(execute(fn, inputs[i]) == before[i]);
  CHECK(!run(f.module, "licm").changed);
}
void licmRetainsMemoryAndCalls() {
  Fixture f;
  auto& external = f.module.addFunction("effect", f.i32, {}, true);
  auto& fn = f.module.addFunction("licm_effects", f.i32, {&f.i1});
  auto& entry = fn.addBlock(); auto& loop = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); auto& slot = b.allocate(f.i32); b.store(f.number(0), slot); b.branch(loop);
  b.setInsertPoint(loop); auto& call = b.call(external, {});
  auto& read = b.load(f.i32, slot, true); auto& value = b.add(call, read); b.store(value, slot);
  b.conditionalBranch(fn.argument(0), loop, exit);
  b.setInsertPoint(exit); b.ret(value);
  const auto before = print(f.module);
  CHECK(!run(f.module, "licm").changed && print(f.module) == before);
}
void indvarsEquivalentAndDifferentRecurrences() {
  Fixture f;
  auto& fn = f.module.addFunction("induction", f.i32, {&f.i32});
  auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
  Builder b(entry); b.branch(header);
  b.setInsertPoint(header); auto& index = b.phi(f.i32); auto& duplicate = b.phi(f.i32); auto& different = b.phi(f.i32);
  index.addIncoming(f.number(0), entry); duplicate.addIncoming(f.number(0), entry); different.addIncoming(f.number(1), entry);
  auto& test = b.compare(Predicate::ULT, index, fn.argument(0)); b.conditionalBranch(test, body, exit);
  b.setInsertPoint(body); auto& a = b.add(index, f.number(1));
  auto& c = b.add(f.number(1), duplicate); auto& d = b.add(different, f.number(1)); b.branch(header);
  index.addIncoming(a, body); duplicate.addIncoming(c, body); different.addIncoming(d, body);
  b.setInsertPoint(exit); auto& sum = b.add(index, duplicate); b.ret(b.add(sum, different));
  std::vector<std::uint64_t> before;
  for (unsigned n = 0; n < 15; ++n) before.push_back(execute(fn, {n}));
  CHECK(run(f.module, "indvars").executions[0].removed_instructions == 2);
  CHECK(count(fn, Opcode::Phi) == 2);
  for (unsigned n = 0; n < 15; ++n) CHECK(execute(fn, {n}) == before[n]);
  CHECK(!run(f.module, "indvars").changed);
}
void unrollConstantsAndObservableCalls() {
  for (unsigned n : {0u, 1u, 5u, 16u, 17u}) {
    Fixture f;
    auto& effect = f.module.addFunction("effect", f.i32, {&f.i32}, true);
    auto& fn = f.module.addFunction("unroll", f.i32, {});
    auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
    Builder b(entry); b.branch(header);
    b.setInsertPoint(header); auto& index = b.phi(f.i32); auto& total = b.phi(f.i32);
    auto& first = b.phi(f.i32); auto& second = b.phi(f.i32);
    index.addIncoming(f.number(0), entry); total.addIncoming(f.number(0), entry);
    first.addIncoming(f.number(11), entry); second.addIncoming(f.number(22), entry);
    auto& test = b.compare(Predicate::ULT, index, f.number(n)); b.conditionalBranch(test, body, exit);
    b.setInsertPoint(body); auto& called = b.call(effect, {&index}); auto& sum = b.add(total, called);
    auto& inc = b.add(index, f.number(1)); b.branch(header);
    index.addIncoming(inc, body); total.addIncoming(sum, body);
    first.addIncoming(second, body); second.addIncoming(first, body);
    b.setInsertPoint(exit); auto& output = b.phi(f.i32); output.addIncoming(total, header);
    auto& state = b.sub(first, second); b.ret(b.add(output, state));
    std::vector<std::uint64_t> trace;
    auto handler = [&](const Function&, const std::vector<std::uint64_t>& args) {
      trace.push_back(args.at(0)); return args.at(0) + 1;
    };
    const auto expected = execute(fn, {}, handler); const auto expected_trace = trace; trace.clear();
    const auto text = print(f.module);
    CHECK(run(f.module, "loop-unroll").changed == (n <= 16));
    CHECK(execute(fn, {}, handler) == expected && trace == expected_trace);
    if (n <= 16) {
      FunctionAnalysisManager analyses(f.module); CHECK(analyses.loopInfo(fn)->loops().empty());
      CHECK(count(fn, Opcode::Call) == n);
    } else CHECK(print(f.module) == text);
    CHECK(!run(f.module, "loop-unroll").changed);
  }
}
void instcombineIntegerIdentities() {
  for (unsigned bits : {1u, 8u, 32u, 64u}) {
    Fixture f; const auto& type = f.context.intType(bits);
    auto number = [&](std::uint64_t value) -> ConstantInt& { return f.context.integer(type, value); };
    auto& fn = f.module.addFunction("combine", type, {&type}); Builder b(fn.addBlock());
    auto& start = b.add(number(7), fn.argument(0)); auto& chain = b.add(start, number(9));
    auto& identity = b.mul(chain, number(1)); auto& zero = b.sub(fn.argument(0), fn.argument(0));
    b.ret(b.add(identity, zero));
    const std::vector<std::uint64_t> inputs{0, 1, 127, 255, 0xffffffff, ~std::uint64_t{0}};
    std::vector<std::uint64_t> expected;
    for (auto input : inputs) expected.push_back(execute(fn, {input}));
    CHECK(run(f.module, "instcombine").changed);
    for (std::size_t i = 0; i < inputs.size(); ++i) CHECK(execute(fn, {inputs[i]}) == expected[i]);
    CHECK(!run(f.module, "instcombine").changed);
  }
}
void simplifyCfgDeadEdgesAndMerging() {
  for (bool duplicate : {false, true}) {
    Fixture f;
    auto& effect = f.module.addFunction("effect", f.i32, {}, true);
    auto& fn = f.module.addFunction("cfg", f.i32, {&f.i1, &f.i32});
    auto& entry = fn.addBlock(); auto& yes = fn.addBlock(); auto& no = fn.addBlock(); auto& merge = fn.addBlock();
    Builder b(entry);
    Value& branch_condition = duplicate ? static_cast<Value&>(fn.argument(0)) : f.context.integer(f.i1, 1);
    b.conditionalBranch(branch_condition, yes, duplicate ? yes : no);
    b.setInsertPoint(yes);
    Value* incoming = &fn.argument(1);
    if (duplicate) {
      auto& phi = b.phi(f.i32); phi.addIncoming(fn.argument(1), entry); phi.addIncoming(fn.argument(1), entry); incoming = &phi;
    }
    auto& sum = b.add(*incoming, f.number(3)); b.branch(merge);
    b.setInsertPoint(no); auto& call = b.call(effect, {}); b.branch(merge);
    b.setInsertPoint(merge); auto& phi = b.phi(f.i32); phi.addIncoming(sum, yes); phi.addIncoming(call, no); b.ret(phi);
    const auto before = execute(fn, {0, 7});
    CHECK(run(f.module, "simplifycfg").changed);
    CHECK(fn.blocks().size() == 1 && count(fn, Opcode::Call) == 0 && count(fn, Opcode::Phi) == 0);
    CHECK(execute(fn, {0, 7}) == before && execute(fn, {1, 7}) == before);
    CHECK(!run(f.module, "simplifycfg").changed);
  }
}
void sccpExecutableEdgesAndLoopLattice() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.i32, {}, true);
  auto& fn = f.module.addFunction("sparse", f.i32, {&f.i32});
  auto& entry = fn.addBlock(); auto& yes = fn.addBlock(); auto& no = fn.addBlock(); auto& merge = fn.addBlock();
  Builder b(entry); auto& test = b.compare(Predicate::EQ, f.number(3), f.number(3)); b.conditionalBranch(test, yes, no);
  b.setInsertPoint(yes); auto& seven = b.add(f.number(4), f.number(3)); b.branch(merge);
  b.setInsertPoint(no); auto& called = b.call(effect, {}); b.branch(merge);
  b.setInsertPoint(merge); auto& phi = b.phi(f.i32); phi.addIncoming(seven, yes); phi.addIncoming(called, no);
  b.ret(b.add(phi, fn.argument(0)));
  CHECK(execute(fn, {19}) == 26);
  CHECK(run(f.module, "sccp").changed && execute(fn, {19}) == 26);
  CHECK(count(fn, Opcode::Call) == 0 && fn.blocks().size() == 1);
  CHECK(!run(f.module, "sccp").changed);

  auto& loop_fn = f.module.addFunction("dynamic", f.i32, {&f.i32});
  auto& start = loop_fn.addBlock(); auto& header = loop_fn.addBlock(); auto& body = loop_fn.addBlock(); auto& exit = loop_fn.addBlock();
  b.setInsertPoint(start); b.branch(header);
  b.setInsertPoint(header); auto& index = b.phi(f.i32); index.addIncoming(f.number(0), start);
  auto& condition = b.compare(Predicate::ULT, index, loop_fn.argument(0)); b.conditionalBranch(condition, body, exit);
  b.setInsertPoint(body); auto& inc = b.add(index, f.number(1)); b.branch(header); index.addIncoming(inc, body);
  b.setInsertPoint(exit); b.ret(index);
  run(f.module, "sccp");
  for (unsigned n = 0; n < 20; ++n) CHECK(execute(loop_fn, {n}) == n);
  CHECK(count(loop_fn, Opcode::Phi) == 1);
}
void gvnDominanceAndMemoryBarriers() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.context.voidType(), {}, true);
  auto& fn = f.module.addFunction("numbering", f.i32, {&f.i1, &f.i32});
  auto& entry = fn.addBlock(); auto& yes = fn.addBlock(); auto& no = fn.addBlock(); auto& merge = fn.addBlock();
  Builder b(entry); b.add(fn.argument(1), f.number(1)); b.conditionalBranch(fn.argument(0), yes, no);
  b.setInsertPoint(yes); auto& a = b.add(f.number(1), fn.argument(1)); b.branch(merge);
  b.setInsertPoint(no); auto& c = b.add(fn.argument(1), f.number(1)); b.branch(merge);
  b.setInsertPoint(merge); auto& phi = b.phi(f.i32); phi.addIncoming(a, yes); phi.addIncoming(c, no);
  auto& slot = b.allocate(f.i32); b.store(phi, slot);
  auto& read = b.load(f.i32, slot); b.call(effect, {}); auto& after_call = b.load(f.i32, slot);
  b.ret(b.add(read, after_call));
  auto handler = [](const Function&, const std::vector<std::uint64_t>&) { return 0; };
  const auto expected = execute(fn, {0, 19}, handler);
  CHECK(run(f.module, "gvn").changed);
  CHECK(count(fn, Opcode::Load) == 1 && count(fn, Opcode::Call) == 1);
  CHECK(execute(fn, {0, 19}, handler) == expected && execute(fn, {1, 19}, handler) == expected);
  CHECK(!run(f.module, "gvn").changed);
}
void reassociateModularTrees() {
  for (bool multiply : {false, true}) {
    Fixture f; const auto& type = f.context.intType(8);
    auto& fn = f.module.addFunction("reassociate", type, {&type, &type}); Builder b(fn.addBlock());
    auto& three = f.context.integer(type, 3); auto& seven = f.context.integer(type, 7);
    auto& left = multiply ? b.mul(fn.argument(0), three) : b.add(fn.argument(0), three);
    auto& right = multiply ? b.mul(seven, fn.argument(1)) : b.add(seven, fn.argument(1));
    b.ret(multiply ? b.mul(left, right) : b.add(left, right));
    std::vector<std::uint64_t> before;
    for (auto a : {0u, 1u, 127u, 255u}) before.push_back(execute(fn, {a, 23}));
    CHECK(run(f.module, "reassociate").changed);
    CHECK(count(fn, multiply ? Opcode::Mul : Opcode::Add) == 2);
    std::size_t i = 0;
    for (auto a : {0u, 1u, 127u, 255u}) CHECK(execute(fn, {a, 23}) == before[i++]);
    CHECK(!run(f.module, "reassociate").changed);
  }
}
void callGraphRecursionAndEscapes() {
  Fixture f;
  auto& external = f.module.addFunction("external", f.i32, {}, true);
  auto& first = f.module.addFunction("first", f.i32, {}, false, Linkage::Internal);
  auto& second = f.module.addFunction("second", f.i32, {}, false, Linkage::Internal);
  auto& exposed = f.module.addFunction("exposed", f.i32, {}, false, Linkage::Internal);
  auto& entry = f.module.addFunction("entry", f.context.pointerType(), {});
  Builder b(first.addBlock()); b.ret(b.call(second, {}));
  b.setInsertPoint(second.addBlock()); b.call(external, {}); b.ret(b.call(first, {}));
  b.setInsertPoint(exposed.addBlock()); auto& ret = b.ret(f.number(0));
  b.setInsertPoint(entry.addBlock()); b.ret(exposed);
  ModuleAnalysisManager analyses(f.module); const auto graph = analyses.callGraph();
  CHECK(graph->recursive(first) && graph->recursive(second) && !graph->recursive(exposed));
  CHECK(graph->node(second).calls_external && graph->node(exposed).external_caller);
  CHECK(!graph->node(first).external_caller && graph == analyses.callGraph());
  CHECK(!run(f.module, "basiccg").changed);
  ret.setOperand(0, f.number(1)); CHECK(!graph->fresh() && graph != analyses.callGraph());
}
void functionAttributesEffectsAndInvalidation() {
  Fixture f;
  auto& pure = f.module.addFunction("pure", f.i32, {}, false, Linkage::Internal);
  auto& caller = f.module.addFunction("caller", f.i32, {}, false, Linkage::Internal);
  auto& reader = f.module.addFunction("reader", f.i32, {&f.context.pointerType()}, false, Linkage::Internal);
  auto& writer = f.module.addFunction("writer", f.context.voidType(), {&f.context.pointerType()}, false, Linkage::Internal);
  auto& recursive = f.module.addFunction("recursive", f.i32, {}, false, Linkage::Internal);
  Builder b(pure.addBlock()); b.ret(f.number(42));
  b.setInsertPoint(caller.addBlock()); b.ret(b.call(pure, {}));
  b.setInsertPoint(reader.addBlock()); b.ret(b.load(f.i32, reader.argument(0)));
  b.setInsertPoint(writer.addBlock()); auto& store = b.store(f.number(7), writer.argument(0)); b.retVoid();
  b.setInsertPoint(recursive.addBlock()); b.ret(b.call(recursive, {}));
  CHECK(run(f.module, "function-attrs").changed);
  CHECK(pure.attributes().memory == MemoryEffects::None && caller.attributes().no_recurse);
  CHECK(reader.attributes().memory == MemoryEffects::ReadOnly);
  CHECK(writer.attributes().memory == MemoryEffects::WriteOnly && !recursive.attributes().no_recurse);
  CHECK(print(f.module).find("memory(none) norecurse") != std::string::npos);
  CHECK(!run(f.module, "function-attrs").changed);
  store.setOperand(0, f.number(9));
  CHECK(caller.attributes().memory == MemoryEffects::Unknown && !caller.attributes().no_recurse);
  CHECK(run(f.module, "function-attrs").changed);
}
void ipsccpConstantsAndObservableCalls() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.context.voidType(), {}, true);
  auto& callee = f.module.addFunction("constant", f.i32, {&f.i32}, false, Linkage::Internal);
  auto& caller = f.module.addFunction("entry", f.i32, {});
  Builder b(callee.addBlock()); b.call(effect, {}); b.ret(b.add(callee.argument(0), f.number(2)));
  b.setInsertPoint(caller.addBlock()); auto& call = b.call(callee, {&f.number(40)}); b.ret(b.add(call, f.number(1)));
  CHECK(run(f.module, "ipsccp").changed);
  CHECK(callee.argument(0).uses().empty());
  CHECK(caller.blocks()[0]->instructions().back()->operand(0).kind() == ValueKind::ConstantInt);
  CHECK(static_cast<ConstantInt&>(caller.blocks()[0]->instructions().back()->operand(0)).bits() == 43);
  CHECK(count(caller, Opcode::Call) == 1 && count(callee, Opcode::Call) == 1);
  CHECK(!run(f.module, "ipsccp").changed);
}
void ipsccpPreservesPublicParameters() {
  Fixture f;
  auto& public_fn = f.module.addFunction("public", f.i32, {&f.i32});
  auto& caller = f.module.addFunction("entry", f.i32, {});
  Builder b(public_fn.addBlock()); b.ret(public_fn.argument(0));
  b.setInsertPoint(caller.addBlock()); b.ret(b.call(public_fn, {&f.number(7)}));
  CHECK(!run(f.module, "ipsccp").changed && !public_fn.argument(0).uses().empty());
}
void inlinePreservesEvaluationAndPublicCalls() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.i32, {&f.i32}, true);
  auto& callee = f.module.addFunction("callee", f.i32, {&f.i32}, false, Linkage::Internal);
  auto& public_fn = f.module.addFunction("public", f.i32, {&f.i32});
  auto& caller = f.module.addFunction("entry", f.i32, {&f.i32});
  Builder b(callee.addBlock()); auto& inside = b.call(effect, {&callee.argument(0)}); b.ret(b.add(inside, f.number(3)));
  b.setInsertPoint(public_fn.addBlock()); b.ret(public_fn.argument(0));
  b.setInsertPoint(caller.addBlock()); auto& argument = b.call(effect, {&caller.argument(0)});
  auto& value = b.call(callee, {&argument}); b.ret(b.call(public_fn, {&value}));
  std::vector<std::uint64_t> trace;
  nvc::test::CallHandler handler;
  handler = [&](const Function& function, const std::vector<std::uint64_t>& args) -> std::uint64_t {
    if (!function.isDeclaration()) return execute(function, args, handler);
    trace.push_back(args.at(0)); return args.at(0) + 1;
  };
  const auto before = execute(caller, {19}, handler); const auto before_trace = trace; trace.clear();
  CHECK(run(f.module, "inline").executions[0].rewritten_instructions == 1);
  CHECK(execute(caller, {19}, handler) == before && trace == before_trace);
  CHECK(count(caller, Opcode::Call) == 3); // Argument, inlined effect, public call.
  CHECK(!run(f.module, "inline").changed);
}
void tailRecursionStateAndEffects() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.context.voidType(), {&f.i32}, true);
  auto& fn = f.module.addFunction("sum", f.i32, {&f.i32, &f.i32}, false, Linkage::Internal);
  auto& entry = fn.addBlock(); auto& recurse = fn.addBlock(); auto& done = fn.addBlock();
  Builder b(entry); auto& test = b.compare(Predicate::EQ, fn.argument(0), f.number(0)); b.conditionalBranch(test, done, recurse);
  b.setInsertPoint(done); b.ret(fn.argument(1));
  b.setInsertPoint(recurse); b.call(effect, {&fn.argument(0)});
  auto& next = b.sub(fn.argument(0), f.number(1)); auto& total = b.add(fn.argument(1), fn.argument(0));
  b.ret(b.call(fn, {&next, &total}));
  std::vector<std::uint64_t> trace; nvc::test::CallHandler handler;
  handler = [&](const Function& function, const std::vector<std::uint64_t>& args) -> std::uint64_t {
    if (!function.isDeclaration()) return execute(function, args, handler);
    trace.push_back(args.at(0)); return 0;
  };
  std::vector<std::uint64_t> results; std::vector<std::vector<std::uint64_t>> traces;
  for (unsigned n = 0; n < 15; ++n) { trace.clear(); results.push_back(execute(fn, {n, 7}, handler)); traces.push_back(trace); }
  CHECK(run(f.module, "tailcallelim").executions[0].changed_loops == 1);
  CHECK(count(fn, Opcode::Call) == 1 && count(fn, Opcode::Phi) == 2);
  for (unsigned n = 0; n < 15; ++n) {
    trace.clear(); CHECK(execute(fn, {n, 7}, handler) == results[n] && trace == traces[n]);
  }
  CHECK(!run(f.module, "tailcallelim").changed);
}
void globaloptReadonlyAndPublicIdentity() {
  Fixture f;
  auto& value = f.module.addGlobal("value", f.i32, 42, false, Linkage::Internal);
  auto& public_value = f.module.addGlobal("public_value", f.i32, 7);
  auto& fn = f.module.addFunction("globals", f.i32, {}); Builder b(fn.addBlock());
  b.store(f.number(42), value); auto& a = b.load(f.i32, value); auto& c = b.load(f.i32, public_value); b.ret(b.add(a, c));
  CHECK(execute(fn, {}) == 49 && print(f.module).find("internal global i32 42") != std::string::npos);
  CHECK(run(f.module, "globalopt").changed && execute(fn, {}) == 49);
  CHECK(f.module.globals().size() == 1 && count(fn, Opcode::Load) == 1 && count(fn, Opcode::Store) == 0);
  CHECK(!run(f.module, "globalopt").changed);
}
void globaloptMutableEscapedAndVolatile() {
  for (int mode = 0; mode < 3; ++mode) {
    Fixture f;
    auto& global = f.module.addGlobal("keep", f.i32, 42, false, Linkage::Internal);
    auto& effect = f.module.addFunction("effect", f.context.voidType(), {&f.context.pointerType()}, true);
    auto& fn = f.module.addFunction("keep_global", f.i32, {});
    Builder b(fn.addBlock());
    if (mode == 0) b.store(f.number(7), global);
    if (mode == 1) b.call(effect, {&global});
    b.ret(b.load(f.i32, global, mode == 2));
    const auto before = print(f.module);
    CHECK(!run(f.module, "globalopt").changed && print(f.module) == before);
  }
}
void deadargelimSignatureAndEvaluation() {
  Fixture f;
  auto& effect = f.module.addFunction("effect", f.i32, {}, true);
  auto& callee = f.module.addFunction("callee", f.i32, {&f.i32, &f.i32, &f.i32}, false, Linkage::Internal);
  auto& caller = f.module.addFunction("entry", f.i32, {&f.i32});
  Builder b(callee.addBlock()); b.ret(b.add(callee.argument(1), f.number(3)));
  b.setInsertPoint(caller.addBlock()); auto& evaluated = b.call(effect, {});
  b.ret(b.call(callee, {&evaluated, &caller.argument(0), &f.number(99)}));
  std::size_t calls = 0; nvc::test::CallHandler handler;
  handler = [&](const Function& function, const std::vector<std::uint64_t>& args) -> std::uint64_t {
    if (!function.isDeclaration()) return execute(function, args, handler);
    ++calls; return 7;
  };
  CHECK(execute(caller, {19}, handler) == 22 && calls == 1); calls = 0;
  CHECK(run(f.module, "deadargelim").executions[0].changed_symbols == 2);
  CHECK(callee.arguments().size() == 1 && callee.argument(0).index() == 0);
  CHECK(execute(caller, {19}, handler) == 22 && calls == 1 && count(caller, Opcode::Call) == 2);
  CHECK(caller.arguments().size() == 1 && !run(f.module, "deadargelim").changed);
}
void constmergeAddressIdentityAndType() {
  Fixture f;
  auto& a = f.module.addGlobal("a", f.i32, 7, true, Linkage::Internal, true);
  auto& c = f.module.addGlobal("c", f.i32, 7, true, Linkage::Internal, true);
  f.module.addGlobal("identity_one", f.i32, 7, true, Linkage::Internal);
  f.module.addGlobal("identity_two", f.i32, 7, true, Linkage::Internal);
  f.module.addGlobal("public", f.i32, 7, true, Linkage::External, true);
  f.module.addGlobal("wide", f.context.intType(64), 7, true, Linkage::Internal, true);
  auto& fn = f.module.addFunction("constants", f.i32, {}); Builder b(fn.addBlock());
  auto& left = b.load(f.i32, a); auto& right = b.load(f.i32, c); b.ret(b.add(left, right));
  CHECK(execute(fn, {}) == 14);
  CHECK(run(f.module, "constmerge").executions[0].removed_globals == 1);
  CHECK(f.module.globals().size() == 5 && a.uses().size() == 2 && execute(fn, {}) == 14);
  CHECK(!run(f.module, "constmerge").changed);
}
void internalizeRequiresExplicitExports() {
  Fixture f;
  auto& global = f.module.addGlobal("public_value", f.i32, 7);
  f.module.addGlobal("private_value", f.i32, 9);
  auto& entry = f.module.addFunction("entry", f.i32, {});
  auto& helper = f.module.addFunction("helper", f.i32, {});
  Builder b(entry.addBlock()); b.ret(f.number(7)); b.setInsertPoint(helper.addBlock()); b.ret(f.number(9));
  const auto before = print(f.module);
  PassManager rejected; rejected.add("internalize"); bool failed = false;
  try { rejected.run(f.module); } catch (const std::invalid_argument&) { failed = true; }
  CHECK(failed && print(f.module) == before);
  PassManager accepted; accepted.setExportedSymbols({"entry", "public_value"}); accepted.add("internalize");
  CHECK(accepted.run(f.module).changed);
  CHECK(entry.linkage() == Linkage::External && global.linkage() == Linkage::External);
  CHECK(helper.linkage() == Linkage::Internal && !accepted.run(f.module).changed);
  CHECK(run(f.module, "globaldce").changed && f.module.functions().size() == 1 && f.module.globals().size() == 1);
}
void stripDeadDebugCyclesPreservesSource() {
  Fixture f;
  const auto live_type = f.module.addDebugRecord(DebugRecordKind::Type, "i32");
  const auto unit = f.module.addDebugRecord(DebugRecordKind::CompileUnit, "test.nova"); f.module.addDebugRoot(unit);
  const auto subprogram = f.module.addDebugRecord(DebugRecordKind::Subprogram, "entry", {live_type});
  const auto variable = f.module.addDebugRecord(DebugRecordKind::Variable, "x", {live_type});
  const auto dead_a = f.module.addDebugRecord(DebugRecordKind::Type, "dead_a");
  const auto dead_c = f.module.addDebugRecord(DebugRecordKind::Type, "dead_c", {dead_a});
  f.module.setDebugReferences(dead_a, {dead_c});
  auto& fn = f.module.addFunction("entry", f.i32, {}); fn.setDebugInfo(subprogram);
  Builder b(fn.addBlock()); auto& value = b.add(f.number(1), f.number(2));
  value.setDebugReferences({variable}); value.setSourceLocation({"test.nova", 9, 7}); b.ret(value);
  CHECK(run(f.module, "strip-dead-debug-info").executions[0].changed_symbols == 2);
  CHECK(f.module.debugRecords().size() == 4 && value.sourceLocation()->line == 9);
  CHECK(value.debugReferences().at(0) == variable && execute(fn, {}) == 3);
  CHECK(!run(f.module, "strip-dead-debug-info").changed);
}
void instnamerRealNamesAndCollisions() {
  Fixture f;
  auto& fn = f.module.addFunction("naming", f.i32, {&f.i32}); auto& block = fn.addBlock(); block.setLocalName("arg0");
  Builder b(block); auto& first = b.add(fn.argument(0), f.number(1)); first.setLocalName("i0");
  auto& second = b.mul(first, f.number(2)); b.ret(second);
  CHECK(print(f.module).find("%arg0.1") != std::string::npos);
  CHECK(run(f.module, "instnamer").executions[0].rewritten_instructions == 2);
  CHECK(fn.argument(0).localName() == "arg1" && second.localName() == "i1");
  CHECK(block.localName() == "arg0" && first.localName() == "i0");
  CHECK(print(f.module).find("%\"i1\"") != std::string::npos && execute(fn, {7}) == 16);
  bool failed = false;
  try { second.setLocalName("arg1"); } catch (const std::invalid_argument&) { failed = true; }
  CHECK(failed && !run(f.module, "instnamer").changed);
}
void allPassesIntegrationWithLoopAndEffects() {
  Fixture f;
  auto& global = f.module.addGlobal("initial", f.i32, 3, false, Linkage::Internal);
  auto& effect = f.module.addFunction("effect", f.i32, {&f.i32}, true);
  auto& helper = f.module.addFunction("helper", f.i32, {&f.i32}, false, Linkage::Internal);
  const auto debug_type = f.module.addDebugRecord(DebugRecordKind::Type, "i32");
  const auto variable = f.module.addDebugRecord(DebugRecordKind::Variable, "effect", {debug_type});
  f.module.addDebugRecord(DebugRecordKind::Type, "unused");
  Builder b(helper.addBlock()); auto& call = b.call(effect, {&helper.argument(0)});
  call.setSourceLocation({"integration.nova", 17, 3}); call.setDebugReferences({variable});
  b.ret(b.add(call, f.number(1)));
  auto& fn = f.module.addFunction("entry", f.i32, {&f.i32, &f.i32});
  auto& entry = fn.addBlock(); auto& header = fn.addBlock(); auto& body = fn.addBlock(); auto& exit = fn.addBlock();
  b.setInsertPoint(entry); auto& index = b.allocate(f.i32); auto& total = b.allocate(f.i32);
  b.store(f.number(0), index); b.store(b.load(f.i32, global), total); b.branch(header);
  b.setInsertPoint(header); auto& test = b.compare(Predicate::ULT, b.load(f.i32, index), fn.argument(0));
  b.conditionalBranch(test, body, exit);
  b.setInsertPoint(body); auto& current = b.load(f.i32, index); auto& invoked = b.call(helper, {&current});
  auto& addition = b.add(invoked, fn.argument(1));
  b.store(b.add(b.load(f.i32, total), addition), total);
  b.store(b.add(current, f.number(1)), index); b.branch(header);
  b.setInsertPoint(exit); b.ret(b.load(f.i32, total));
  std::vector<std::uint64_t> trace; nvc::test::CallHandler handler;
  handler = [&](const Function& function, const std::vector<std::uint64_t>& args) -> std::uint64_t {
    if (!function.isDeclaration()) return execute(function, args, handler);
    trace.push_back(args.at(0)); return args.at(0) * 2;
  };
  std::vector<std::vector<std::uint64_t>> inputs{{0, 0}, {1, 7}, {9, 19}, {13, 0xffffffff}};
  std::vector<std::uint64_t> expected; std::vector<std::vector<std::uint64_t>> expected_traces;
  for (const auto& input : inputs) {
    trace.clear(); expected.push_back(execute(fn, input, handler)); expected_traces.push_back(trace);
  }
  PassManager pipeline; pipeline.setExportedSymbols({"entry"});
  for (auto name : PassManager::retainedNames()) pipeline.add(name);
  CHECK(pipeline.run(f.module).executions.size() == 36);
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    trace.clear(); CHECK(execute(fn, inputs[i], handler) == expected[i] && trace == expected_traces[i]);
  }
  bool source_retained = false;
  for (const auto& function : f.module.functions())
    for (const auto& block : function->blocks())
      for (const auto& instruction : block->instructions())
        if (instruction->sourceLocation() && instruction->sourceLocation()->line == 17) source_retained = true;
  CHECK(source_retained && print(f.module).find("integration.nova") != std::string::npos);
}
} // namespace

int main() {
  const std::vector<std::pair<const char*, std::function<void()>>> tests{
      {"dce recursive chains", dceChains},
      {"dce observable effects", dceEffects},
      {"dce live phis and control", dcePreservesLivePhiAndControl},
      {"adce dead cycles and observable infinite loops", adceDeadCycles},
      {"closed erase set keeps live users", eraseClosedSetRejectsLiveUsers},
      {"globaldce visibility and recursion", globalDceVisibilityAndRecursion},
      {"globaldce function address exposure", globalDceEscapedAddress},
      {"unused external prototypes", stripUnusedPrototypes},
      {"data relocation targets stay live", dataRelocationKeepsFunctionLive},
      {"basic-aa facts and invalidation", aliasFactsAndInvalidation},
      {"basic-aa escaped address", aliasEscapeIsConservative},
      {"memdep definitions and barriers", memoryDependenceFacts},
      {"dse overwritten stores and observing reads", dseOverwritesAndReads},
      {"dse alias call and volatile barriers", dseBarriers},
      {"dse unread local retains calls", dseUnreadLocalPreservesEvaluation},
      {"sroa nested fields and equivalent addresses", sroaNestedAggregates},
      {"sroa escapes volatile and GEP bounds", sroaEscapesVolatileAndInvalidGep},
      {"postdomtree real virtual and infinite exits", postdominatorsExitsAndInfiniteRegions},
      {"loops nesting and invalidation", naturalLoopNesting},
      {"loops self edge and irreducible cycle", naturalLoopSelfAndIrreducible},
      {"loop-simplify preheader latch exit phis", loopSimplifyEdgesAndPhis},
      {"loop-rotate zero trip state and exits", loopRotateZeroTripAndState},
      {"scalar-evolution recurrence and wrapping bounds", scalarEvolutionRecurrencesAndBounds},
      {"da memory directions and loop carrying", dependenceDirectionsAndLoopCarrying},
      {"licm invariant chains and zero trip", licmInvariantChains},
      {"licm memory and call barriers", licmRetainsMemoryAndCalls},
      {"indvars equivalent and distinct recurrences", indvarsEquivalentAndDifferentRecurrences},
      {"loop-unroll bounded counts calls and parallel phis", unrollConstantsAndObservableCalls},
      {"instcombine integer widths and identities", instcombineIntegerIdentities},
      {"simplifycfg dead edges and block merging", simplifyCfgDeadEdgesAndMerging},
      {"sccp executable edges and loop lattice", sccpExecutableEdgesAndLoopLattice},
      {"gvn dominance store forwarding and call barrier", gvnDominanceAndMemoryBarriers},
      {"reassociate modular add and multiply trees", reassociateModularTrees},
      {"basiccg recursion address exposure and invalidation", callGraphRecursionAndEscapes},
      {"function-attrs effects and module invalidation", functionAttributesEffectsAndInvalidation},
      {"ipsccp arguments returns and observable calls", ipsccpConstantsAndObservableCalls},
      {"ipsccp public parameters remain unknown", ipsccpPreservesPublicParameters},
      {"inline evaluation order effects and public boundary", inlinePreservesEvaluationAndPublicCalls},
      {"tailcallelim state and observable call sequence", tailRecursionStateAndEffects},
      {"globalopt readonly storage and public identity", globaloptReadonlyAndPublicIdentity},
      {"globalopt mutable escaped volatile preservation", globaloptMutableEscapedAndVolatile},
      {"deadargelim signature and argument effects", deadargelimSignatureAndEvaluation},
      {"constmerge preserves address identity visibility and type", constmergeAddressIdentityAndType},
      {"internalize explicit exports and globaldce integration", internalizeRequiresExplicitExports},
      {"strip-dead-debug-info cycles and diagnostic source", stripDeadDebugCyclesPreservesSource},
      {"instnamer real names collision avoidance and stability", instnamerRealNamesAndCollisions},
      {"all 36 passes loop calls source and effect integration", allPassesIntegrationWithLoopAndEffects}};
  for (const auto& test : tests) {
    try { test.second(); }
    catch (const std::exception& error) {
      std::cerr << "FAIL " << test.first << ": " << error.what() << '\n'; return 1;
    }
  }
  std::cout << tests.size() << " middle-end optimization tests passed\n";
}
