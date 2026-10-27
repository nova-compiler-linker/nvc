#include "nvc/lowering/Pipeline.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#endif

int main(int argc,char**argv) {
#ifdef _WIN32
  // Preserve the exact IR bytes used by the delivery manifest fingerprint.
  if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
#endif
  namespace ast=nova::ast::v1;
  using namespace nvc::lowering;
  using namespace nvc::diagnostics;
  try {
    std::string manifest_path,language_path;
    bool checked=false;
    for(int i=1;i<argc;++i) {
      std::string option=argv[i];
      if(option=="--manifest"&&i+1<argc)manifest_path=argv[++i];
      else if(option=="--lang"&&i+1<argc)language_path=argv[++i];
      else if(option=="--checked")checked=true;
      else throw std::invalid_argument("usage: nvc-lower-demo [--checked] [--manifest FILE] [--lang PACK]");
    }
    Catalog catalog;
    if(!language_path.empty()){std::ifstream file(language_path,std::ios::binary);if(!file)throw std::runtime_error("cannot open language pack");catalog=Catalog::load(file);}
    TextConsumer printer(std::cerr,{},catalog);Engine engine(printer);
    ast::TranslationUnit unit{};unit.contract_version={1,0};unit.semantic_baseline=semanticBaseline;unit.checks={true,true,true,true,true,true};
    const std::string source="function main() -> int { return 42; }\n";
    unit.files.push_back({"demo.nova",source});
    unit.scopes={ {ast::ScopeKind::Module,std::nullopt,{1}}, {ast::ScopeKind::Function,ast::ScopeId{1},{1}}, {ast::ScopeKind::Block,ast::ScopeId{2},{1}} };
    unit.modules.push_back({"demo","main",{1},{},{{1}}});unit.primary_modules.push_back({1});
    unit.types={ast::BuiltinType{ast::BuiltinKind::Void},ast::BuiltinType{ast::BuiltinKind::Int}};
    unsigned next=1;auto node=[&]{return ast::NodeHeader{{next++},{{1},0,static_cast<std::uint32_t>(source.size())},ast::SourceOrigin::Written};};
    ast::FunctionDecl function{};function.result={{2},ast::ResultMode::Value};function.result_type_explicit=true;function.execution=ast::ExecutionKind::Sync;function.linkage=ast::Linkage::Exported;function.function_scope={2};
    unit.declarations.push_back({node(),"main",{1},{1},std::nullopt,ast::Visibility::Public,function});
    auto add=[&](ast::ExprPayload payload,ast::TypeId type,ast::Category category){unit.expressions.push_back({node(),{type,category,{true,false,false},ast::Completion::MayComplete,std::nullopt},std::move(payload)});return ast::ExprId{static_cast<std::uint32_t>(unit.expressions.size())};};
    auto result=add(ast::IntLiteral{checked?40:42},{2},ast::Category::Value);
    if(checked){auto two=add(ast::IntLiteral{2},{2},ast::Category::Value);result=add(ast::BinaryExpr{ast::BinaryOp::Add,result,two},{2},ast::Category::Value);}
    unit.statements.push_back({node(),ast::ReturnStmt{{1},result}});
    auto body=add(ast::BlockExpr{{3},{{1}},std::nullopt},{1},ast::Category::Void);
    std::get<ast::FunctionDecl>(unit.declarations[0].payload).body=body;
    LoweringOptions options;options.target={"x86_64-unknown-linux-gnu",""};options.emit_entrypoint=true;
    auto artifact=compile(unit,options,{"mem2reg","instcombine","simplifycfg","dce","verify"});
    if(!artifact){engine.emit(artifact.error());return 1;}
    if(!manifest_path.empty()) {
      std::ofstream manifest(manifest_path,std::ios::binary);if(!manifest)throw std::runtime_error("cannot open manifest output");
      manifest<<artifact.value().manifest;manifest.close();if(!manifest)throw std::runtime_error("cannot write manifest output");
    }
    std::cout<<artifact.value().llvm_ir;return std::cout?0:2;
  } catch(const std::exception& error){std::cerr<<"nvc-lower-demo: "<<error.what()<<'\n';return 2;}
}
