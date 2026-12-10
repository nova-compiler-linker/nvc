#include "Fixture.h"
#include "nvc/runtime/ABI.h"
#include "nvc/ir/Verifier.h"
#include "nvc/middle/PassManager.h"
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace nvc::lowering;
using namespace nvc::lowering::test;
namespace {
void check(bool value, int line) { if(!value) throw std::runtime_error("check failed at line "+std::to_string(line)); }
#define CHECK(x) check(static_cast<bool>(x), __LINE__)
std::filesystem::path output;
std::string emit(Fixture& f, const std::string& name) {
  auto result=lower(f.unit,f.options);
  if(!result) { for(auto& d:result.error().diagnostics) std::cerr<<d.id<<": "<<d.message<<'\n'; throw std::runtime_error("lowering failed: "+name); }
  auto diagnostics=nvc::ir::verify(*result.value().module);
  if(!diagnostics.empty()) { for(auto& d:diagnostics) std::cerr<<"verify "<<name<<": "<<d.message<<'\n'; }
  CHECK(diagnostics.empty());
  auto text=emitBackendIR(*result.value().module); CHECK(text);
  if(!output.empty()) { std::ofstream file(output/(name+".ll")); file<<text.value(); std::ofstream(output/(name+".json"))<<emitBackendManifest(result.value()); }
  // Every current pass must remain conservative on newly supported operations.
  nvc::middle::PassManager passes;
  for(auto name:nvc::middle::PassManager::retainedNames()) passes.add(name);
  std::vector<std::string> exports;
  for(const auto& function:result.value().module->functions()) if(!function->isDeclaration()&&function->linkage()==nvc::ir::Linkage::External) exports.push_back(function->name());
  passes.setExportedSymbols(exports); (void)passes.run(*result.value().module);
  auto optimized=emitBackendIR(*result.value().module); CHECK(optimized);
  if(!output.empty()) { std::ofstream file(output/(name+".optimized.ll")); file<<optimized.value(); std::ofstream(output/(name+".optimized.json"))<<emitBackendManifest(result.value()); }
  return text.value();
}
void scalar() {
  Fixture f; auto fn=f.function(); auto a=f.parameter(fn,"a",f.int_t),b=f.parameter(fn,"b",f.int_t);
  auto value=f.binary(ast::BinaryOp::Add,f.read(a),f.read(b)); f.body(fn,{f.ret(fn,value)});
  auto text=emit(f,"checked_add"); CHECK(text.find("sext i32")!=std::string::npos); CHECK(text.find("__nova_trap")!=std::string::npos);
  Fixture division; auto d=division.function(); auto x=division.parameter(d,"a",division.int_t),y=division.parameter(d,"b",division.int_t);
  division.body(d,{division.ret(d,division.binary(ast::BinaryOp::Divide,division.read(x),division.read(y)))}); emit(division,"checked_div");
  Fixture conversion; auto c=conversion.function(); auto n=conversion.parameter(c,"f",conversion.float_t);
  auto cast=conversion.expr(conversion.int_t,ast::ConvertExpr{ast::ConversionKind::FloatToInt,ast::ConversionOrigin::Explicit,conversion.read(n)});
  conversion.body(c,{conversion.ret(c,cast)}); emit(conversion,"float_to_int");
}
void strings() {
  Fixture f; auto fn=f.function(); auto s=f.variable("s",f.string_t,f.string("é"));
  auto index=f.expr(f.char_t,ast::IndexExpr{f.read(s),{f.number(1)}},ast::Category::Place);
  auto value=f.expr(f.int_t,ast::ConvertExpr{ast::ConversionKind::CharToInt,ast::ConversionOrigin::Explicit,f.readPlace(index)});
  f.body(fn,{f.stmt(ast::DeclStmt{s}),f.ret(fn,value)}); emit(f,"utf8_index");
  Fixture eq; auto function=eq.function("entry",eq.bool_t);
  eq.body(function,{eq.ret(function,eq.binary(ast::BinaryOp::Equal,eq.string(std::string("a\0b",3)),eq.string(std::string("a\0b",3)),eq.bool_t))}); emit(eq,"string_equal");
}
void assignments() {
  Fixture f; auto fn=f.function(); auto a=f.variable("a",f.int_t,f.number(10)),b=f.variable("b",f.int_t,f.number(32));
  auto swap=f.expr(f.void_t,ast::MultiAssignExpr{{f.place(a),f.place(b)},{f.read(b),f.read(a)}},ast::Category::Void);
  f.body(fn,{f.stmt(ast::DeclStmt{a}),f.stmt(ast::DeclStmt{b}),f.stmt(ast::ExprStmt{swap}),f.ret(fn,f.binary(ast::BinaryOp::Subtract,f.read(a),f.read(b)))}); emit(f,"swap");
}
void arrays() {
  Fixture f; auto fn=f.function(); auto t=f.addType(ast::FixedArrayType{f.int_t,{2,2}});
  auto a=f.variable("array",t,f.expr(t,ast::ArrayLiteral{{f.number(1),f.number(2),f.number(3),f.number(42)}}));
  auto index=f.expr(f.int_t,ast::IndexExpr{f.read(a),{f.number(1),f.number(1)}},ast::Category::Place,true);
  f.body(fn,{f.stmt(ast::DeclStmt{a}),f.ret(fn,f.readPlace(index))}); emit(f,"array_index");
}
void async() {
  Fixture f; auto child=f.function("child",f.int_t,ast::ExecutionKind::Async); f.body(child,{f.ret(child,f.number(42))});
  auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async); auto owner=f.scope(); auto call=f.call(child,{},owner);
  auto task=f.variable("task",f.unit.expressions[call.value-1].info.type,call);
  auto awaited=f.expr(f.int_t,ast::AwaitExpr{f.read(task)});
  f.body(main,{f.stmt(ast::DeclStmt{task}),f.ret(main,awaited)},owner);
  auto text=emit(f,"async_await"); CHECK(text.find(".resume")!=std::string::npos); CHECK(text.find("llvm.coro") == std::string::npos);
}
void objects() {
  Fixture f;
  auto make_class = [&](const std::string& name, std::optional<ast::DeclId> base) {
    ast::ClassDecl c{}; if(base)c.base=ast::BaseClass{*base,ast::Visibility::Public};
    f.unit.declarations.push_back({f.node(),name,{1},{1},std::nullopt,ast::Visibility::Public,c});
    return ast::DeclId{static_cast<std::uint32_t>(f.unit.declarations.size())};
  };
  auto method = [&](ast::DeclId owner, const std::string& name, ast::TypeId result, bool constructor) {
    auto function=f.function(name,result); f.unit.declarations[function.value-1].owner_class=owner;
    f.fn(function).is_constructor=constructor;
    auto t=f.addType(ast::ClassType{owner}); auto self=f.variable("self",t,std::nullopt,ast::Storage::Parameter);
    std::get<ast::VariableDecl>(f.unit.declarations[self.value-1].payload).parameter_role=ast::ParameterRole::Self;
    f.fn(function).self_parameter=self;
    std::get<ast::ClassDecl>(f.unit.declarations[owner.value-1].payload).members.push_back(function);
    return function;
  };
  auto base=make_class("Base",std::nullopt); auto bt=f.addType(ast::ClassType{base});
  auto bc=method(base,"Base.ctor",f.void_t,true); f.body(bc,{});
  auto bm=method(base,"Base.value",f.int_t,false); f.body(bm,{f.ret(bm,f.number(1))});
  auto derived=make_class("Derived",base); auto dt=f.addType(ast::ClassType{derived});
  auto dc=method(derived,"Derived.ctor",f.void_t,true);
  auto self=f.read(*f.fn(dc).self_parameter);
  ast::CallExpr super{bc,ast::DispatchKind::Super,f.scope(),self,ast::ParameterEffectKind::None,{},std::nullopt};
  f.body(dc,{f.stmt(ast::ExprStmt{f.expr(f.void_t,super,ast::Category::Void)})});
  auto dm=method(derived,"Derived.value",f.int_t,false); f.fn(dm).overrides=bm; f.body(dm,{f.ret(dm,f.number(42))});
  auto entry=f.function(); auto object=f.variable("object",dt,f.expr(dt,ast::ConstructExpr{derived,dc,f.scope(),{}}));
  auto cast=f.expr(bt,ast::ConvertExpr{ast::ConversionKind::DerivedToBase,ast::ConversionOrigin::Implicit,f.read(object)});
  ast::CallExpr virtual_call{bm,ast::DispatchKind::Virtual,f.scope(),cast,ast::ParameterEffectKind::None,{},std::nullopt};
  f.body(entry,{f.stmt(ast::DeclStmt{object}),f.ret(entry,f.expr(f.int_t,virtual_call))});
  auto text=emit(f,"virtual_call"); CHECK(text.find("call i32 %")!=std::string::npos);
  auto value_begin=text.find("define i32 @\"Base.value\"");
  CHECK(value_begin!=std::string::npos);
  auto value_end=text.find("\n}",value_begin);
  CHECK(value_end!=std::string::npos);
  auto value_function=text.substr(value_begin,value_end-value_begin);
  CHECK(value_function.find("__nova_rt_v1_roots_enter")==std::string::npos);
  CHECK(value_function.find("__nova_rt_v1_region_enter")==std::string::npos);
}
void generators() {
  Fixture f; auto gen=f.function("generate",f.int_t,ast::ExecutionKind::Generator);
  f.body(gen,{f.stmt(ast::YieldStmt{gen,f.number(7)}),f.stmt(ast::YieldStmt{gen,f.number(35)}),f.stmt(ast::ReturnStmt{gen,std::nullopt})});
  auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async); auto owner=f.scope();
  auto call=f.call(gen,{},owner); auto stream=f.variable("stream",f.unit.expressions[call.value-1].info.type,call);
  auto sum=f.variable("sum",f.int_t,f.number(0)); auto variable=f.variable("item",f.int_t);
  auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.read(variable)))})});
  auto loop=f.stmt(ast::ForEachStmt{variable,f.scope(),ast::IterableKind::Stream,f.read(stream),body});
  f.body(main,{f.stmt(ast::DeclStmt{sum}),f.stmt(ast::DeclStmt{stream}),loop,f.ret(main,f.read(sum))},owner);
  emit(f,"generator");
  auto abandonment_body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.read(variable)))}),f.stmt(ast::BreakStmt{loop})});
  std::get<ast::ForEachStmt>(f.unit.statements[loop.value-1].payload).body=abandonment_body;
  emit(f,"generator_abandon");
}
void constantArithmetic() {
  auto one_parameter = [](Fixture& f) { auto fn=f.function(); auto p=f.parameter(fn,"p",f.int_t); return std::pair{fn,p}; };
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Add,f.read(p),f.number(1)))});
    auto text=emit(f,"constant_add"); CHECK(text.find("icmp sgt i32")!=std::string::npos); CHECK(text.find("add i32")!=std::string::npos); CHECK(text.find("sext i32")==std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Add,f.number(-1),f.read(p)))});
    auto text=emit(f,"constant_add_left"); CHECK(text.find("icmp slt i32")!=std::string::npos); CHECK(text.find("add i32")!=std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Subtract,f.read(p),f.number(1)))});
    auto text=emit(f,"constant_sub"); CHECK(text.find("icmp slt i32")!=std::string::npos); CHECK(text.find("sub i32")!=std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Multiply,f.read(p),f.number(2)))});
    auto text=emit(f,"constant_mul"); CHECK(text.find("icmp sgt i32")!=std::string::npos); CHECK(text.find("icmp slt i32")!=std::string::npos); CHECK(text.find("mul i32")!=std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Multiply,f.read(p),f.number(1)))});
    auto text=emit(f,"constant_mul_one"); CHECK(text.find("mul i32")==std::string::npos); CHECK(text.find("__nova_trap")==std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Multiply,f.read(p),f.number(0)))});
    auto text=emit(f,"constant_mul_zero"); CHECK(text.find("mul i32")==std::string::npos); CHECK(text.find("__nova_trap")==std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Divide,f.read(p),f.number(1)))});
    auto text=emit(f,"constant_div_one"); CHECK(text.find("sdiv")==std::string::npos); CHECK(text.find("__nova_trap")==std::string::npos); }
  { Fixture f; auto [fn,p]=one_parameter(f); f.body(fn,{f.ret(fn,f.binary(ast::BinaryOp::Remainder,f.read(p),f.number(1)))});
    auto text=emit(f,"constant_mod_one"); CHECK(text.find("srem")==std::string::npos); CHECK(text.find("__nova_trap")==std::string::npos); }
}
void ranges() {
  Fixture f; auto fn=f.function(); auto sum=f.variable("sum",f.int_t,f.number(0)), item=f.variable("item",f.int_t);
  auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.read(item)))})});
  auto loop=f.stmt(ast::ForRangeStmt{item,f.scope(),f.number(0),f.number(10),f.number(1),body});
  f.body(fn,{f.stmt(ast::DeclStmt{sum}),loop,f.ret(fn,f.read(sum))});
  auto range_text=emit(f,"range");
  CHECK(range_text.find("phi i64")!=std::string::npos);
  CHECK(range_text.find("alloca i64")==std::string::npos);
  auto unset=f.options; unset.wide_range_induction=false; CHECK(!lower(f.unit,unset));

  // Async frames spill values at resume boundaries; the induction cursor must
  // stay in a frame slot or the resumed generator can repeat an element.
  Fixture a; auto af=a.function("entry",a.int_t,ast::ExecutionKind::Async);
  auto asum=a.variable("sum",a.int_t,a.number(0)), aitem=a.variable("item",a.int_t);
  auto abody=a.block({a.stmt(ast::ExprStmt{a.assign(asum,a.binary(ast::BinaryOp::Add,a.read(asum),a.read(aitem)))})});
  auto aloop=a.stmt(ast::ForRangeStmt{aitem,a.scope(),a.number(0),a.number(3),a.number(1),abody});
  a.body(af,{a.stmt(ast::DeclStmt{asum}),aloop,a.ret(af,a.read(asum))});
  auto async_range=emit(a,"async_range");
  CHECK(async_range.find("phi i64")==std::string::npos);
}
#include "Additional.inc"
void rejections() {
  Fixture f; auto fn=f.function(); f.body(fn,{f.ret(fn,f.number(42))});
  auto duplicate=f.unit; duplicate.expressions[0].node.id=duplicate.declarations[0].node.id;
  CHECK(!lower(duplicate,f.options));
  auto bad=f.options; bad.target.triple=""; CHECK(!lower(f.unit,bad));
  bad=f.options;bad.target.data_layout="E-p:32:32";CHECK(!lower(f.unit,bad));
  auto cycle=f.unit; cycle.scopes[0].parent=ast::ScopeId{1}; CHECK(!lower(cycle,f.options));
  auto unchecked=f.unit; unchecked.checks.definite_initialization=false; CHECK(!lower(unchecked,f.options));
  Fixture zero; auto z=zero.function(); zero.body(z,{zero.ret(z,zero.binary(ast::BinaryOp::Divide,zero.number(1),zero.number(0)))});
  auto result=lower(zero.unit,zero.options); CHECK(!result && result.error().diagnostics[0].id=="NOVA-R-INT-OVERFLOW");
}
}
int main(int argc,char**argv) {
  try {
    if(argc==2) { output=argv[1]; std::filesystem::create_directories(output); }
    scalar(); strings(); assignments(); arrays(); async(); objects(); generators(); ranges(); constantArithmetic(); references(); views(); aggregateConstants(); arrayIteration(); taskExits(); taskLoopExits(); generatorChildren(); nativeBoundary(); borrowedGenerator(); builtinOutputs(); borrowJoin(); shortCircuit(); rejections();
    std::cout<<"22 lowering groups passed\n";
  } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
