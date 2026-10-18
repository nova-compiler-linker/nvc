#pragma once
#include "nvc/lowering/Lowering.h"
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace nvc::lowering::test {
namespace ast = nova::ast::v1;
struct Fixture {
  ast::TranslationUnit unit;
  LoweringOptions options;
  std::uint32_t next_node = 1;
  ast::TypeId void_t{1}, bool_t{2}, char_t{3}, int_t{4}, float_t{5}, string_t{6};
  Fixture() {
    unit.contract_version = {1,0}; unit.semantic_baseline = semanticBaseline;
    unit.checks = {true,true,true,true,true,true};
    unit.files.push_back({"测试/模块.nova", "lowering fixture\n"});
    unit.scopes.push_back({ast::ScopeKind::Module, std::nullopt, {1}});
    unit.modules.push_back({"测试", "模块", {1}, {}, {}}); unit.primary_modules.push_back({1});
    for (auto kind : {ast::BuiltinKind::Void, ast::BuiltinKind::Bool, ast::BuiltinKind::Char, ast::BuiltinKind::Int, ast::BuiltinKind::Float, ast::BuiltinKind::String}) unit.types.push_back(ast::BuiltinType{kind});
    options.target = {"x86_64-unknown-linux-gnu", ""}; options.wide_range_induction = true;
  }
  ast::NodeHeader node() { return {{next_node++}, {{1},0,8}, ast::SourceOrigin::Synthesized}; }
  ast::ScopeId scope(ast::ScopeKind kind = ast::ScopeKind::Block, ast::ScopeId parent = {1}) {
    unit.scopes.push_back({kind, parent, {1}}); return {static_cast<std::uint32_t>(unit.scopes.size())};
  }
  ast::TypeId addType(ast::Type type) { unit.types.push_back(std::move(type)); return {static_cast<std::uint32_t>(unit.types.size())}; }
  ast::ExprId expr(ast::TypeId type, ast::ExprPayload payload, ast::Category category = ast::Category::Value, bool writable = false) {
    unit.expressions.push_back({node(), {type, category, {true,writable,true}, ast::Completion::MayComplete, std::nullopt}, std::move(payload)});
    return {static_cast<std::uint32_t>(unit.expressions.size())};
  }
  ast::StmtId stmt(ast::StmtPayload payload) { unit.statements.push_back({node(), std::move(payload)}); return {static_cast<std::uint32_t>(unit.statements.size())}; }
  ast::ExprId number(std::int32_t n) { return expr(int_t, ast::IntLiteral{n}); }
  ast::ExprId boolean(bool n) { return expr(bool_t, ast::BoolLiteral{n}); }
  ast::ExprId floating(double n) { std::uint64_t bits; std::memcpy(&bits,&n,8); return expr(float_t, ast::FloatLiteral{bits}); }
  ast::ExprId string(std::string text) { return expr(string_t, ast::StringLiteral{std::move(text)}); }
  ast::DeclId function(std::string name = "entry", ast::TypeId result = {4}, ast::ExecutionKind execution = ast::ExecutionKind::Sync) {
    ast::FunctionDecl f{}; f.result={result,ast::ResultMode::Value}; f.result_type_explicit=true;
    f.execution=execution; f.linkage=ast::Linkage::Exported; f.function_scope=scope(ast::ScopeKind::Function);
    unit.declarations.push_back({node(), name, {1}, {1}, std::nullopt, ast::Visibility::Public, f});
    ast::DeclId id{static_cast<std::uint32_t>(unit.declarations.size())};
    unit.modules[0].declarations.push_back(id); options.symbols[id.value]=name; return id;
  }
  ast::FunctionDecl& fn(ast::DeclId id) { return std::get<ast::FunctionDecl>(unit.declarations.at(id.value-1).payload); }
  ast::DeclId variable(std::string name, ast::TypeId type, std::optional<ast::ExprId> initial = std::nullopt, ast::Storage storage = ast::Storage::Local, ast::BindingMode binding = ast::BindingMode::Value) {
    ast::VariableDecl v{type,storage,binding,false,false,ast::ParameterRole::User,initial};
    unit.declarations.push_back({node(),name,{1},{1},std::nullopt,ast::Visibility::Private,v}); return {static_cast<std::uint32_t>(unit.declarations.size())};
  }
  ast::DeclId parameter(ast::DeclId function, std::string name, ast::TypeId type, ast::BindingMode binding = ast::BindingMode::Value) {
    auto p = variable(name,type,std::nullopt,ast::Storage::Parameter,binding); fn(function).parameters.push_back(p); return p;
  }
  ast::ExprId place(ast::DeclId id, bool write = true) {
    auto type = std::get<ast::VariableDecl>(unit.declarations.at(id.value-1).payload).type;
    return expr(type, ast::DeclRefExpr{id}, ast::Category::Place, write);
  }
  ast::ExprId read(ast::DeclId id) { auto p=place(id,false); return expr(unit.expressions.at(p.value-1).info.type,ast::ReadExpr{p}); }
  ast::ExprId readPlace(ast::ExprId p) { return expr(unit.expressions.at(p.value-1).info.type,ast::ReadExpr{p}); }
  ast::ExprId binary(ast::BinaryOp op, ast::ExprId left, ast::ExprId right, ast::TypeId type = {4}) { return expr(type,ast::BinaryExpr{op,left,right}); }
  ast::ExprId assign(ast::DeclId variable, ast::ExprId value) { return expr(void_t,ast::AssignExpr{place(variable),value},ast::Category::Void); }
  ast::ExprId block(std::vector<ast::StmtId> statements, std::optional<ast::ExprId> tail = std::nullopt, std::optional<ast::ScopeId> id = std::nullopt) {
    auto type = tail ? unit.expressions.at(tail->value-1).info.type : void_t;
    auto category = tail ? unit.expressions.at(tail->value-1).info.category : ast::Category::Void;
    return expr(type,ast::BlockExpr{id.value_or(scope()),std::move(statements),tail},category);
  }
  void body(ast::DeclId function, std::vector<ast::StmtId> statements, std::optional<ast::ScopeId> id = std::nullopt) { auto b=block(std::move(statements),std::nullopt,id); fn(function).body=b; }
  ast::StmtId ret(ast::DeclId function, ast::ExprId value) { return stmt(ast::ReturnStmt{function,value}); }
  ast::ExprId call(ast::DeclId function, std::vector<ast::ExprId> args = {}, std::optional<ast::ScopeId> owner = std::nullopt) {
    auto f=fn(function); std::vector<ast::CallArgument> arguments;
    for (std::size_t i=0;i<args.size();++i) arguments.push_back({args[i],std::get<ast::VariableDecl>(unit.declarations.at(f.parameters.at(i).value-1).payload).binding,ast::ParameterEffectKind::None});
    ast::TypeId type=f.result.type;
    if(f.execution==ast::ExecutionKind::Async) type=addType(ast::TaskType{function,f.result.type});
    if(f.execution==ast::ExecutionKind::Generator) type=addType(ast::StreamType{function,f.result.type});
    auto category = type.value==void_t.value ? ast::Category::Void : ast::Category::Value;
    return expr(type,ast::CallExpr{function,ast::DispatchKind::Direct,scope(),std::nullopt,ast::ParameterEffectKind::None,arguments,owner},category);
  }
};
}
