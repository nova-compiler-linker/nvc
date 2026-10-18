#define TEST_SUITE_NAME "compiler"
#include "../test_main.h"
#include "nova/Frontend.h"
#include "nova/Lower/Emitter.h"
#include "nvc/lowering/Pipeline.h"
#include "nvc/driver/Compiler.h"

namespace {
nvc::lowering::LoweringOptions options() {
  nvc::lowering::LoweringOptions o;
  o.target.triple="x86_64-unknown-linux-gnu";
  o.emit_entrypoint=true;
  return o;
}
nova::FrontendResult source(const std::string& text) {
  return nova::compileFrontendFromMemory({{"test.nova",text}},"main");
}
}
TEST(source_is_readonly_and_both_baselines_are_checked) {
  auto front=source("function main() -> int { return 42; }");
  EXPECT(front.success); if(!front.translationUnit)return;
  auto& unit=*front.translationUnit;
  std::string before,after;nova::dumpTranslationUnit(unit,before);
  auto result=nvc::lowering::compile(unit,options(),{"mem2reg","instcombine","verify"});
  EXPECT(bool(result));nova::dumpTranslationUnit(unit,after);EXPECT_EQ(before,after);
  EXPECT_EQ(unit.semantic_baseline,std::string(nvc::lowering::frontendSemanticBaseline));
  unit.semantic_baseline=nvc::lowering::semanticBaseline;
  EXPECT(bool(nvc::lowering::compile(unit,options())));
  unit.semantic_baseline="nova-unknown";
  EXPECT(!nvc::lowering::compile(unit,options()));
  unit.semantic_baseline=nvc::lowering::frontendSemanticBaseline;
  unit.checks.static_borrow_lifetimes=false;
  EXPECT(!nvc::lowering::compile(unit,options()));
}
TEST(failed_frontend_cannot_produce_artifacts) {
  nova::FrontendOptions input;input.inputFiles={"file-that-does-not-exist.nova"};
  auto result=nvc::driver::compile(input,options());
  EXPECT(!result);if(!result)EXPECT(!result.error().diagnostics.empty());
  auto front=source("function main() -> int { return true; }");
  EXPECT(!front.success);EXPECT(!front.translationUnit);
}
TEST(target_and_pass_selection_stay_explicit) {
  auto front=source("function main() -> int { return 42; }");
  EXPECT(front.success);if(!front.translationUnit)return;
  auto o=options();o.target.triple.clear();EXPECT(!nvc::lowering::compile(*front.translationUnit,o));
  o=options();o.target.data_layout="wrong";EXPECT(!nvc::lowering::compile(*front.translationUnit,o));
  EXPECT(!nvc::lowering::compile(*front.translationUnit,options(),{"unknown-pass"}));
}
TEST(generator_contract_keeps_resumed_flow_and_lexical_owner) {
  auto front=source("async function count() -> int { yield 1; yield 2; } async function main() -> int { let s=count(); let n=0; for x in s { n=n+x; } return n; }");
  EXPECT(front.success);if(!front.translationUnit)return;
  bool owner=false;
  for(const auto& e:front.translationUnit->expressions)
    if(const auto* call=std::get_if<nova::ast::v1::CallExpr>(&e.payload);call && call->task_owner)owner=true;
  EXPECT(owner);
  auto result=nvc::lowering::compile(*front.translationUnit,options());
  if(!result)for(const auto& d:result.error().diagnostics)std::printf("%s\n",d.message.c_str());
  EXPECT(bool(result));
}
TEST(public_functions_are_exported_and_private_helpers_stay_internal) {
  auto front=source("private function helper() -> int { return 42; } function entry() -> int { return helper(); } function main() -> int { return entry(); }");
  EXPECT(front.success);if(!front.translationUnit)return;
  namespace ast=nova::ast::v1;
  for(const auto& d:front.translationUnit->declarations) {
    if(d.name=="entry")EXPECT_EQ(std::get<ast::FunctionDecl>(d.payload).linkage,ast::Linkage::Exported);
    if(d.name=="helper")EXPECT_EQ(std::get<ast::FunctionDecl>(d.payload).linkage,ast::Linkage::Internal);
  }
  auto result=nvc::lowering::compile(*front.translationUnit,options(),{"ipsccp","deadargelim","inline","globaldce","verify"});
  EXPECT(bool(result));
  if(result)EXPECT(result.value().manifest.find("entry")!=std::string::npos);
}
TEST(sync_callers_cannot_hide_generator_calls) {
  auto front=source("async function count() -> int { yield 1; } function main() -> int { let s=count(); return 0; }");
  EXPECT(!front.success);EXPECT(!front.translationUnit);
}
int main(){return testfw::runAll(TEST_SUITE_NAME);}
