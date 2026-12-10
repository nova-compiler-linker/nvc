#include "nvc/ir/IR.h"
#include "nvc/ir/Printer.h"
#include "nvc/ir/Verifier.h"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace nvc::ir;

void check(bool condition, const char* expression, int line) {
  if (!condition) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
}
#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

template <class Callable> void rejects(Callable&& callable) {
  bool rejected = false;
  try { callable(); } catch (const std::invalid_argument&) { rejected = true; }
  CHECK(rejected);
}

bool has(const Module& module, VerificationCode code) {
  for (const auto& diagnostic : verify(module)) if (diagnostic.code == code) return true;
  return false;
}
void valid(const Module& module) {
  const auto diagnostics = verify(module);
  if (!diagnostics.empty()) throw std::runtime_error(diagnostics.front().message);
}

struct Fixture {
  Context context;
  Module module{context, "test", {"x86_64-unknown-unknown", ""}};
  const Type& i1() { return context.intType(1); }
  const Type& i8() { return context.intType(8); }
  const Type& i32() { return context.intType(32); }
  ConstantInt& integer(std::uint64_t bits) { return context.integer(i32(), bits); }
};

void contextAndConstants() {
  Fixture f;
  CHECK(&f.i32() == &f.context.intType(32));
  CHECK(&f.context.integer(f.i8(), 511) == &f.context.integer(f.i8(), 255));
  CHECK(f.context.integer(f.i8(), 256).bits() == 0);
  CHECK(f.context.integer(f.i1(), 3).bits() == 1);
  rejects([&] { f.context.intType(0); });
  rejects([&] { f.context.intType(65); });
  rejects([&] { f.context.integer(f.context.pointerType(), 0); });
  Context other;
  rejects([&] { f.context.integer(other.intType(32), 1); });
  rejects([&] { f.module.addFunction("foreign", other.intType(32), {}); });
}

void replacementAndErasure() {
  Fixture f;
  auto& function = f.module.addFunction("replace", f.i32(), {&f.i32()});
  auto& block = function.addBlock();
  Builder builder(block);
  auto& sum = builder.add(function.argument(0), function.argument(0));
  auto& product = builder.mul(sum, sum);
  builder.ret(product);
  CHECK(function.argument(0).uses().size() == 2);
  CHECK(sum.uses().size() == 2);
  rejects([&] { block.erase(sum); });
  rejects([&] { sum.replaceAllUsesWith(f.context.integer(f.i8(), 3)); });
  sum.replaceAllUsesWith(f.integer(3));
  CHECK(sum.uses().empty());
  CHECK(f.integer(3).uses().size() == 2);
  CHECK(&product.operand(0) == &f.integer(3));
  CHECK(&product.operand(1) == &f.integer(3));
  block.erase(sum);
  CHECK(function.argument(0).uses().empty());
  valid(f.module);
}

void symbolTableAfterErasure() {
  Fixture f;
  auto& dead_function = f.module.addFunction("dead_function", f.i32(), {});
  Builder(dead_function.addBlock()).ret(f.integer(1));
  auto& dead_global = f.module.addGlobal("dead_global", f.i32(), 0, false, Linkage::Internal);

  f.module.eraseFunctions({&dead_function});
  f.module.eraseGlobals({&dead_global});

  // Reusing erased names proves the shared symbol table was cleaned without
  // reading the name out of an already-destroyed function or global.
  auto& replacement = f.module.addFunction("dead_function", f.i32(), {});
  Builder(replacement.addBlock()).ret(f.integer(2));
  auto& replacement_global = f.module.addGlobal("dead_global", f.i32(), 0, false, Linkage::Internal);
  CHECK(replacement.name() == "dead_function");
  CHECK(replacement_global.name() == "dead_global");
  valid(f.module);
}

void dataReferenceKeepsFunctionLive() {
  Fixture f;
  auto& target = f.module.addFunction("target", f.i32(), {}, true);
  f.module.addData("vtable", std::string(8, '\0'), {{0, &target}}, true);
  rejects([&] { f.module.eraseFunctions({&target}); });
  CHECK(f.module.functions().size() == 1);
  CHECK(print(f.module).find("@\"target\"") != std::string::npos);
  valid(f.module);
}

void diamondGolden() {
  Fixture f;
  auto& function = f.module.addFunction("choose", f.i32(), {&f.i1(), &f.i32(), &f.i32()});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& no = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  builder.conditionalBranch(function.argument(0), yes, no);
  builder.setInsertPoint(yes);
  builder.branch(merge);
  builder.setInsertPoint(no);
  builder.branch(merge);
  builder.setInsertPoint(merge);
  auto& phi = builder.phi(f.i32());
  phi.addIncoming(function.argument(1), yes);
  phi.addIncoming(function.argument(2), no);
  builder.ret(phi);
  valid(f.module);
  const std::string expected =
      "source_filename = \"test\"\n"
      "target triple = \"x86_64-unknown-unknown\"\n\n"
      "define i32 @\"choose\"(i1 %arg0, i32 %arg1, i32 %arg2) {\n"
      "bb0:\n  br i1 %arg0, label %bb1, label %bb2\n"
      "bb1:\n  br label %bb3\n"
      "bb2:\n  br label %bb3\n"
      "bb3:\n  %v0 = phi i32 [ %arg1, %bb1 ], [ %arg2, %bb2 ]\n"
      "  ret i32 %v0\n}\n";
  CHECK(print(f.module) == expected);
  CHECK(print(f.module) == print(f.module));
}

void emptyDefinitionAndMissingTerminator() {
  Fixture f;
  auto& function = f.module.addFunction("empty", f.i32(), {});
  CHECK(has(f.module, VerificationCode::EmptyDefinition));
  auto& block = function.addBlock();
  Builder builder(block);
  builder.add(f.integer(1), f.integer(2));
  CHECK(has(f.module, VerificationCode::MissingTerminator));
  rejects([&] { print(f.module); });
  builder.ret(f.integer(3));
  valid(f.module);
}

void operandTypeCorruption() {
  Fixture f;
  auto& function = f.module.addFunction("types", f.i32(), {&f.i32(), &f.i1()});
  Builder builder(function.addBlock());
  auto& sum = builder.add(function.argument(0), f.integer(1));
  builder.ret(sum);
  sum.setOperand(1, function.argument(1));
  CHECK(has(f.module, VerificationCode::TypeMismatch));
  rejects([&] { print(f.module); });
}

void foreignArgument() {
  Fixture f;
  auto& first = f.module.addFunction("first", f.i32(), {});
  auto& second = f.module.addFunction("second", f.i32(), {&f.i32()});
  Builder builder(first.addBlock());
  builder.ret(second.argument(0));
  builder.setInsertPoint(second.addBlock());
  builder.ret(second.argument(0));
  CHECK(has(f.module, VerificationCode::ForeignValue));
}

void foreignBranch() {
  Fixture f;
  auto& first = f.module.addFunction("first", f.context.voidType(), {});
  auto& second = f.module.addFunction("second", f.context.voidType(), {});
  auto& first_block = first.addBlock();
  auto& first_exit = first.addBlock();
  auto& second_block = second.addBlock();
  Builder builder(first_block);
  auto& branch = builder.branch(first_exit);
  builder.setInsertPoint(first_exit);
  builder.retVoid();
  builder.setInsertPoint(second_block);
  builder.retVoid();
  branch.setOperand(0, second_block);
  CHECK(has(f.module, VerificationCode::ForeignValue));
}

void nonDominatingValue(bool phi_use) {
  Fixture f;
  auto& function = f.module.addFunction("dominance", f.i32(), {&f.i1(), &f.i32()});
  auto& entry = function.addBlock();
  auto& yes = function.addBlock();
  auto& no = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  builder.conditionalBranch(function.argument(0), yes, no);
  builder.setInsertPoint(yes);
  auto& sum = builder.add(function.argument(1), f.integer(1));
  builder.branch(merge);
  builder.setInsertPoint(no);
  builder.branch(merge);
  builder.setInsertPoint(merge);
  if (phi_use) {
    auto& phi = builder.phi(f.i32());
    phi.addIncoming(sum, yes);
    phi.addIncoming(sum, no); // sum is unavailable on this predecessor edge.
    builder.ret(phi);
  } else {
    builder.ret(sum); // The no branch bypasses the definition.
  }
  CHECK(has(f.module, VerificationCode::NotDominated));
}

void loopPhi() {
  Fixture f;
  auto& function = f.module.addFunction("loop", f.i32(), {&f.i32()});
  auto& entry = function.addBlock();
  auto& header = function.addBlock();
  auto& body = function.addBlock();
  auto& exit = function.addBlock();
  Builder builder(entry);
  builder.branch(header);
  builder.setInsertPoint(header);
  auto& phi = builder.phi(f.i32());
  phi.addIncoming(f.integer(0), entry);
  auto& condition = builder.compare(Predicate::SLT, phi, function.argument(0));
  builder.conditionalBranch(condition, body, exit);
  builder.setInsertPoint(body);
  auto& next = builder.add(phi, f.integer(1));
  builder.branch(header);
  phi.addIncoming(next, body);
  builder.setInsertPoint(exit);
  builder.ret(phi);
  valid(f.module);
  CHECK(print(f.module).find("phi i32 [ 0, %bb0 ], [ %v2, %bb2 ]") != std::string::npos);
  phi.setOperand(3, entry);
  CHECK(has(f.module, VerificationCode::InvalidPhi));
}

void duplicateEdges() {
  Fixture f;
  auto& function = f.module.addFunction("edges", f.i32(), {&f.i1()});
  auto& entry = function.addBlock();
  auto& merge = function.addBlock();
  Builder builder(entry);
  builder.conditionalBranch(function.argument(0), merge, merge);
  builder.setInsertPoint(merge);
  auto& phi = builder.phi(f.i32());
  phi.addIncoming(f.integer(1), entry);
  CHECK(has(f.module, VerificationCode::InvalidPhi));
  phi.addIncoming(f.integer(1), entry);
  builder.ret(phi);
  valid(f.module);
  phi.setOperand(2, f.integer(2));
  CHECK(has(f.module, VerificationCode::InvalidPhi));
}

void builderGuards() {
  Fixture f;
  rejects([&] { f.module.addFunction("bad", f.i32(), {&f.context.voidType()}); });
  auto& function = f.module.addFunction("guards", f.i32(), {});
  rejects([&] { f.module.addFunction("guards", f.i32(), {}); });
  auto& entry = function.addBlock();
  Builder builder(entry);
  builder.add(f.integer(1), f.integer(2));
  rejects([&] { builder.phi(f.i32()); });
  rejects([&] { builder.retVoid(); });
  rejects([&] { builder.conditionalBranch(f.integer(1), entry, entry); });
  builder.ret(f.integer(0));
  rejects([&] { builder.add(f.integer(1), f.integer(2)); });
  valid(f.module);
}

void forwardReference() {
  Fixture f;
  auto& function = f.module.addFunction("forward", f.i32(), {});
  Builder builder(function.addBlock());
  auto& first = builder.add(f.integer(1), f.integer(2));
  auto& second = builder.mul(first, f.integer(3));
  builder.ret(second);
  first.setOperand(0, second);
  CHECK(has(f.module, VerificationCode::NotDominated));
}

void directCalls() {
  Fixture f;
  auto& callee = f.module.addFunction("external", f.i32(), {&f.i32()}, true);
  auto& other = f.module.addFunction("other", f.i32(), {}, true);
  auto& caller = f.module.addFunction("caller", f.i32(), {});
  Builder builder(caller.addBlock());
  rejects([&] { builder.call(callee, {}); });
  rejects([&] { builder.call(callee, {&f.context.integer(f.i8(), 3)}); });
  auto& call = builder.call(callee, {&f.integer(5)});
  builder.ret(call);
  valid(f.module);
  CHECK(print(f.module).find("call i32 @\"external\"(i32 5)") != std::string::npos);
  call.setOperand(0, other);
  CHECK(has(f.module, VerificationCode::TypeMismatch));
  rejects([&] { callee.addBlock(); });
}

void sharedContextAndDestruction() {
  Context context;
  auto& constant = context.integer(context.intType(32), 7);
  {
    Module first(context, "one", {"x86_64-unknown-unknown", ""});
    Module second(context, "two", {"x86_64-unknown-unknown", ""});
    auto& a = first.addFunction("a", context.intType(32), {});
    auto& b = second.addFunction("b", context.intType(32), {});
    Builder(a.addBlock()).ret(constant);
    Builder(b.addBlock()).ret(constant);
    CHECK(constant.uses().size() == 2);
    valid(first);
    valid(second);
  }
  CHECK(constant.uses().empty());
}

void integerPrintingAndEscaping() {
  Fixture f;
  auto& small = f.module.addFunction("a\"b\n", f.i8(), {});
  Builder(small.addBlock()).ret(f.context.integer(f.i8(), 255));
  const auto& i64 = f.context.intType(64);
  auto& large = f.module.addFunction("minimum", i64, {});
  Builder(large.addBlock()).ret(f.context.integer(i64, std::uint64_t{1} << 63));
  const auto text = print(f.module);
  CHECK(text.find("@\"a\\22b\\0A\"") != std::string::npos);
  CHECK(text.find("ret i8 -1") != std::string::npos);
  CHECK(text.find("ret i64 -9223372036854775808") != std::string::npos);
}

void voidPointerAndDouble() {
  Fixture f;
  auto& logger = f.module.addFunction("log", f.context.voidType(), {}, true);
  auto& caller = f.module.addFunction("caller", f.context.voidType(), {});
  Builder builder(caller.addBlock());
  builder.call(logger, {});
  builder.retVoid();
  auto& pointer = f.module.addFunction("pointer", f.context.pointerType(), {&f.context.pointerType()});
  Builder(pointer.addBlock()).ret(pointer.argument(0));
  auto& floating = f.module.addFunction("floating", f.context.doubleType(), {&f.context.doubleType()});
  Builder(floating.addBlock()).ret(floating.argument(0));
  valid(f.module);
  const auto text = print(f.module);
  CHECK(text.find("call void @\"log\"()") != std::string::npos);
  CHECK(text.find("ret ptr %arg0") != std::string::npos);
  CHECK(text.find("ret double %arg0") != std::string::npos);
}

void extendedOperations() {
  Fixture f;auto& fp=f.context.doubleType();
  auto& function=f.module.addFunction("extended",f.i32(),{&fp});Builder b(function.addBlock());
  auto& sum=b.binary(Opcode::FAdd,function.argument(0),f.context.floating(0));
  auto& order=b.floatingCompare(FloatPredicate::ORD,sum,sum);
  auto& cast=b.cast(Opcode::FPToSI,sum,f.i32());auto& selected=b.select(order,cast,f.integer(0));b.ret(selected);
  valid(f.module);sum.setOperand(1,f.integer(2));CHECK(has(f.module,VerificationCode::TypeMismatch));
  sum.setOperand(1,f.context.floating(0));valid(f.module);
  cast.setOperand(0,f.integer(1));CHECK(has(f.module,VerificationCode::TypeMismatch));
  rejects([&]{b.cast(Opcode::SExt,f.integer(1),f.i8());});
}
void callExtensionAndDataOwnership() {
  Fixture f;auto& target=f.module.addFunction("byte",f.i8(),{&f.i8()},true);
  target.setReturnZeroExtend(true);target.argument(0).setZeroExtend(true);
  auto& entry=f.module.addFunction("entry",f.i8(),{});Builder b(entry.addBlock());
  auto& call=b.call(target,{&f.context.integer(f.i8(),255)});b.ret(call);valid(f.module);
  CHECK(print(f.module).find("call zeroext i8 @\"byte\"(i8 zeroext -1)")!=std::string::npos);
  target.argument(0).setZeroExtend(false);CHECK(has(f.module,VerificationCode::TypeMismatch));
  call.setCallABI(target);valid(f.module);
  Context context;Module left(context,"left",{"x86_64-unknown-linux-gnu",""}),right(context,"right",{"x86_64-unknown-linux-gnu",""});
  auto& foreign=left.addData("foreign","x");auto& fn=right.addFunction("read",context.intType(8),{});Builder r(fn.addBlock());r.ret(r.load(context.intType(8),foreign));
  CHECK(has(right,VerificationCode::ForeignValue));
}

void entryAndPhiRules() {
  Fixture f;
  auto& function = f.module.addFunction("cycle", f.context.voidType(), {});
  auto& entry = function.addBlock();
  Builder builder(entry);
  builder.branch(entry);
  CHECK(has(f.module, VerificationCode::EntryPredecessor));
  Fixture other;
  auto& g = other.module.addFunction("phi", other.i32(), {});
  Builder phi_builder(g.addBlock());
  auto& phi = phi_builder.phi(other.i32());
  phi_builder.ret(phi);
  CHECK(has(other.module, VerificationCode::InvalidPhi));
}

void unreachableBlock() {
  Fixture f;
  auto& function = f.module.addFunction("dead", f.i32(), {});
  Builder builder(function.addBlock());
  builder.ret(f.integer(0));
  builder.setInsertPoint(function.addBlock());
  builder.unreachable();
  valid(f.module);
  CHECK(print(f.module).find("unreachable") != std::string::npos);
}
} // namespace

int main() {
  const std::vector<std::pair<const char*, std::function<void()>>> tests = {
      {"context and constants", contextAndConstants},
      {"use replacement and erasure", replacementAndErasure},
      {"symbol table after erasure", symbolTableAfterErasure},
      {"data reference keeps function live", dataReferenceKeepsFunctionLive},
      {"diamond and deterministic text", diamondGolden},
      {"empty and unterminated definitions", emptyDefinitionAndMissingTerminator},
      {"operand type corruption", operandTypeCorruption},
      {"foreign argument", foreignArgument},
      {"foreign branch", foreignBranch},
      {"non-dominating ordinary use", [] { nonDominatingValue(false); }},
      {"non-dominating phi edge", [] { nonDominatingValue(true); }},
      {"loop phi and invalid predecessor", loopPhi},
      {"duplicate CFG edges", duplicateEdges},
      {"builder guards", builderGuards},
      {"forward SSA use", forwardReference},
      {"direct calls", directCalls},
      {"shared constants and teardown", sharedContextAndDestruction},
      {"integer text and escaping", integerPrintingAndEscaping},
      {"void, pointer and double signatures", voidPointerAndDouble},
      {"extended operation verification", extendedOperations},
      {"call extensions and data ownership", callExtensionAndDataOwnership},
      {"entry and phi rules", entryAndPhiRules},
      {"unreachable block", unreachableBlock},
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
  std::cout << passed << " middle-end IR tests passed\n";
  return 0;
}
