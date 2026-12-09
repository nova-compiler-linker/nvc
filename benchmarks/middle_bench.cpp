#include "../tests/lowering/Fixture.h"
#include "nvc/middle/PassManager.h"
#ifdef NVC_HAVE_FRONTEND
#include "nova/Frontend.h"
#endif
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
    std::string name="range_sum",directory,source;unsigned size=32,iterations=7,warmup=2;bool verify_each=false;
    for(int i=1;i<argc;++i) {
      std::string option=argv[i];if(i+1==argc&&option!="--verify-each")throw std::invalid_argument("missing option value");std::string value=i+1<argc?argv[i+1]:"";
      if(option=="--source")source=value;else if(option=="--case")name=value;else if(option=="--size")size=std::stoul(value);else if(option=="--iterations")iterations=std::stoul(value);else if(option=="--warmup")warmup=std::stoul(value);else if(option=="--output")directory=value;else if(option=="--verify-each"){verify_each=true;continue;}else throw std::invalid_argument("unknown option");
      ++i;
    }
    if(!size||size>(source.empty()?96u:1000000u)||!iterations||iterations>1000||warmup>100)throw std::invalid_argument("size=1..96 for typed AST, size=1..1000000 for source; iterations=1..1000, warmup=0..100 required");
    auto fixture=source.empty()?kernel(name,size):Fixture{};fixture.options.verify_lowering_output=false;std::vector<double> frontend,lowering,optimization,serialization,manifest_times,input_verify;
#ifndef NVC_HAVE_FRONTEND
    if(!source.empty())throw std::invalid_argument("source benchmarks require NVC_BUILD_FRONTEND=ON");
#endif
    const std::vector<std::string> passes={"mem2reg","instcombine","simplifycfg","sccp","gvn","dce","verify"};
    std::vector<std::vector<double>> pass_ms(passes.size()),pass_verify_ms(passes.size());
    std::string before,after,manifest;std::size_t instructions=0;
    std::vector<nvc::middle::PassExecution> last_executions;
    for(unsigned i=0;i<warmup+iterations;++i) {
      auto start=Clock::now();auto frontend_end=start;
      const ast::TranslationUnit* input=&fixture.unit;
#ifdef NVC_HAVE_FRONTEND
      nova::FrontendResult parsed;
      if(!source.empty()) {
        nova::FrontendOptions options;options.inputFiles={source};parsed=nova::compileFrontend(options);frontend_end=Clock::now();
        if(!parsed.success || !parsed.translationUnit) {
          std::string message="benchmark frontend failed";
          for(const auto& line:parsed.renderedDiagnostics)message+="\n"+line;
          throw std::runtime_error(message);
        }
        input=&*parsed.translationUnit;
        // The harness ABI is explicit and only overrides the named kernel.
        fixture.options.symbols.clear();unsigned found=0;
        for(std::size_t d=0;d<input->declarations.size();++d)
          if(input->declarations[d].name=="entry" && std::holds_alternative<ast::FunctionDecl>(input->declarations[d].payload)) {
            fixture.options.symbols[static_cast<std::uint32_t>(d+1)]="entry";++found;
          }
        if(found!=1)throw std::runtime_error("source benchmark requires exactly one entry function");
      }
#endif
      auto a=Clock::now();auto result=lower(*input,fixture.options);
      if(!result)throw std::runtime_error(result.error().diagnostics[0].message);
      auto b=Clock::now();
      if(i==warmup) {auto text=emitBackendIR(*result.value().module);if(!text)throw std::runtime_error("invalid baseline IR");before=std::move(text.value());}
      nvc::middle::PassManager manager;for(const auto& pass:passes)manager.add(pass);manager.setVerifyEachPass(verify_each);
      auto c=Clock::now();auto profile=manager.runTimed(*result.value().module);auto d=Clock::now();
      auto text=emitBackendIR(*result.value().module);if(!text)throw std::runtime_error("invalid optimized IR");auto e=Clock::now();
      auto manifest_start=Clock::now();manifest=emitBackendManifest(result.value(),&text.value());auto manifest_end=Clock::now();
      if(profile.executions.size()!=passes.size())throw std::logic_error("pass profile size mismatch");
      last_executions=profile.executions;
      if(i>=warmup){
        frontend.push_back(source.empty()?0.0:us(start,frontend_end));lowering.push_back(us(a,b));
        optimization.push_back(us(c,d));serialization.push_back(us(d,e));
        manifest_times.push_back(us(manifest_start,manifest_end));
        input_verify.push_back(profile.input_verification_milliseconds*1000.0);
        for(std::size_t k=0;k<passes.size();++k){
          pass_ms[k].push_back(profile.executions[k].milliseconds*1000.0);
          pass_verify_ms[k].push_back(profile.executions[k].verification_milliseconds*1000.0);
        }
      }
      after=std::move(text.value());instructions=0;
      for(const auto& fn:result.value().module->functions())for(const auto& block:fn->blocks())instructions+=block->instructions().size();
    }
    if(!directory.empty()) {std::filesystem::create_directories(directory);std::ofstream(directory+"/"+name+".before.ll")<<before;std::ofstream(directory+"/"+name+".ll")<<after;std::ofstream(directory+"/"+name+".json")<<manifest;}
    std::cout<<"{\"case\":\""<<name<<"\",\"input\":\""<<(source.empty()?"typed-ast":"nova-source")<<"\",\"size\":"<<size<<",\"iterations\":"<<iterations<<",\"warmup\":"<<warmup<<",\"target\":\"x86_64-unknown-linux-gnu\",\"compiler\":\""<<__clang_version__<<"\",\"build\":\""
#ifdef NDEBUG
    <<"Release"
#else
    <<"Debug"
#endif
    <<"\",\"frontend_median_us\":"<<median(frontend)<<",\"lowering_median_us\":"<<median(lowering)<<",\"optimization_median_us\":"<<median(optimization)<<",\"serialization_median_us\":"<<median(serialization)
    <<",\"manifest_median_us\":"<<median(manifest_times)<<",\"input_verify_median_us\":"<<median(input_verify)
    <<",\"ir_bytes_before\":"<<before.size()<<",\"ir_bytes_after\":"<<after.size()<<",\"instructions_after\":"<<instructions<<",\"passes\":[";
    for(std::size_t i=0;i<passes.size();++i){if(i)std::cout<<',';std::cout<<'\"'<<passes[i]<<'\"';}std::cout<<"],\"pass_profile\":[";
    for(std::size_t i=0;i<passes.size();++i){
      if(i)std::cout<<',';
      const auto& execution=last_executions[i];
      std::cout<<"{\"name\":\""<<passes[i]<<"\",\"pass_median_us\":"<<median(pass_ms[i])<<",\"verify_median_us\":"<<median(pass_verify_ms[i])
        <<",\"changed\":"<<(execution.changed?1:0)
        <<",\"promoted_allocas\":"<<execution.promoted_allocas
        <<",\"inserted_phis\":"<<execution.inserted_phis
        <<",\"removed_instructions\":"<<execution.removed_instructions
        <<",\"rewritten_instructions\":"<<execution.rewritten_instructions
        <<",\"changed_loops\":"<<execution.changed_loops<<"}";
    }
    std::cout<<"],\"samples_us\":{\"frontend\":[";
    for(std::size_t i=0;i<frontend.size();++i){if(i)std::cout<<',';std::cout<<frontend[i];}std::cout<<"],\"lowering\":[";
    auto samples=[](const std::vector<double>& values){for(std::size_t i=0;i<values.size();++i){if(i)std::cout<<',';std::cout<<values[i];}};
    samples(lowering);std::cout<<"],\"optimization\":[";samples(optimization);std::cout<<"],\"serialization\":[";samples(serialization);
    std::cout<<"],\"manifest\":[";samples(manifest_times);std::cout<<"]}}\n";
  } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
