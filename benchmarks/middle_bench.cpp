#include "../tests/lowering/Fixture.h"
#include "nvc/middle/PassManager.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>

using namespace nvc::lowering;
using namespace nvc::lowering::test;
using Clock=std::chrono::steady_clock;
#ifndef __clang_version__
#define __clang_version__ __VERSION__
#endif
namespace {
Fixture kernel(const std::string& name, unsigned size) {
  Fixture f; f.unit.types.resize(5); // Scalar kernels need no managed runtime.
  if(name=="call_chain") {
    auto helper=f.function("helper");f.fn(helper).linkage=ast::Linkage::Internal;auto x=f.parameter(helper,"x",f.int_t);
    f.body(helper,{f.ret(helper,f.binary(ast::BinaryOp::Add,f.read(x),f.number(1)))});
    auto fn=f.function();auto n=f.parameter(fn,"n",f.int_t);auto value=f.read(n);
    for(unsigned i=0;i<size;++i)value=f.call(helper,{value});f.body(fn,{f.ret(fn,value)});
  } else {
    auto fn=f.function();auto n=f.parameter(fn,"n",f.int_t);
    auto sum=f.variable("sum",f.int_t,f.number(0));std::vector<ast::StmtId> statements{f.stmt(ast::DeclStmt{sum})};
    if(name=="range_sum") {
      auto item=f.variable("i",f.int_t);auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.read(item)))})});
      statements.push_back(f.stmt(ast::ForRangeStmt{item,f.scope(),f.number(0),f.read(n),f.number(1),body}));
    } else if(name=="branch_chain") {
      for(unsigned i=0;i<size;++i) {
        auto condition=f.binary(ast::BinaryOp::Greater,f.read(n),f.number(i),f.bool_t);
        auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.number(1)))})});
        statements.push_back(f.stmt(ast::ExprStmt{f.expr(f.void_t,ast::IfExpr{condition,body,std::nullopt},ast::Category::Void)}));
      }
    } else throw std::invalid_argument("unknown benchmark case");
    statements.push_back(f.ret(fn,f.read(sum)));f.body(fn,std::move(statements));
  }
  return f;
}
double us(Clock::time_point a,Clock::time_point b) {return std::chrono::duration<double,std::micro>(b-a).count();}
double median(std::vector<double> samples) {std::sort(samples.begin(),samples.end());return samples[samples.size()/2];}
}
int main(int argc,char**argv) {
  try {
    std::string name="range_sum",directory;unsigned size=32,iterations=7,warmup=2;
    for(int i=1;i<argc;++i) {
      std::string option=argv[i];if(i+1==argc)throw std::invalid_argument("missing option value");std::string value=argv[++i];
      if(option=="--case")name=value;else if(option=="--size")size=std::stoul(value);else if(option=="--iterations")iterations=std::stoul(value);else if(option=="--warmup")warmup=std::stoul(value);else if(option=="--output")directory=value;else throw std::invalid_argument("unknown option");
    }
    if(!size||size>96||!iterations||iterations>1000||warmup>100)throw std::invalid_argument("size=1..96, iterations=1..1000, warmup=0..100 required");
    auto fixture=kernel(name,size);std::vector<double> lowering,optimization,serialization;
    const std::vector<std::string> passes={"mem2reg","instcombine","simplifycfg","sccp","gvn","dce","verify"};
    std::string before,after,manifest;std::size_t instructions=0;
    for(unsigned i=0;i<warmup+iterations;++i) {
      auto a=Clock::now();auto result=lower(fixture.unit,fixture.options);
      if(!result)throw std::runtime_error(result.error().diagnostics[0].message);
      auto b=Clock::now();
      if(i==warmup) {auto text=emitBackendIR(*result.value().module);if(!text)throw std::runtime_error("invalid baseline IR");before=std::move(text.value());}
      nvc::middle::PassManager manager;for(const auto& pass:passes)manager.add(pass);
      auto c=Clock::now();manager.run(*result.value().module);auto d=Clock::now();
      auto text=emitBackendIR(*result.value().module);if(!text)throw std::runtime_error("invalid optimized IR");auto e=Clock::now();
      if(i>=warmup){lowering.push_back(us(a,b));optimization.push_back(us(c,d));serialization.push_back(us(d,e));}
      after=std::move(text.value());manifest=emitBackendManifest(result.value());instructions=0;
      for(const auto& fn:result.value().module->functions())for(const auto& block:fn->blocks())instructions+=block->instructions().size();
    }
    if(!directory.empty()) {std::filesystem::create_directories(directory);std::ofstream(directory+"/"+name+".before.ll")<<before;std::ofstream(directory+"/"+name+".ll")<<after;std::ofstream(directory+"/"+name+".json")<<manifest;}
    std::cout<<"{\"case\":\""<<name<<"\",\"input\":\"typed-ast\",\"size\":"<<size<<",\"iterations\":"<<iterations<<",\"warmup\":"<<warmup<<",\"target\":\"x86_64-unknown-linux-gnu\",\"compiler\":\""<<__clang_version__<<"\",\"build\":\""
#ifdef NDEBUG
    <<"Release"
#else
    <<"Debug"
#endif
    <<"\",\"lowering_median_us\":"<<median(lowering)<<",\"optimization_median_us\":"<<median(optimization)<<",\"serialization_median_us\":"<<median(serialization)<<",\"ir_bytes_before\":"<<before.size()<<",\"ir_bytes_after\":"<<after.size()<<",\"instructions_after\":"<<instructions<<",\"passes\":[";
    for(std::size_t i=0;i<passes.size();++i){if(i)std::cout<<',';std::cout<<'"'<<passes[i]<<'"';}std::cout<<"],\"samples_us\":{\"lowering\":[";
    auto samples=[](const std::vector<double>& values){for(std::size_t i=0;i<values.size();++i){if(i)std::cout<<',';std::cout<<values[i];}};
    samples(lowering);std::cout<<"],\"optimization\":[";samples(optimization);std::cout<<"],\"serialization\":[";samples(serialization);std::cout<<"]}}\n";
  } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
