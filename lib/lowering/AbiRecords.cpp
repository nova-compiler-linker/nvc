#include "nvc/lowering/Lowering.h"
#include <algorithm>
#include <functional>
#include <set>
#include <stdexcept>
#include <tuple>
namespace nvc::lowering {
namespace {
namespace ast = nova::ast::v1;
using J = std::string;
J quote(const std::string& value) {
  static constexpr char hex[]="0123456789abcdef";
  J out="\"";
  for(unsigned char c:value) {
    if(c=='"'||c=='\\'){out+='\\';out+=static_cast<char>(c);}
    else if(c<32){out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
    else out+=static_cast<char>(c);
  }
  return out+'"';
}
J object(std::initializer_list<std::pair<std::string,J>> fields) {
  J out="{";bool first=true;
  for(const auto& field:fields){if(!first)out+=',';first=false;out+=quote(field.first)+':'+field.second;}
  return out+'}';
}
J array(const std::vector<J>& values) {
  J out="[";for(std::size_t i=0;i<values.size();++i){if(i)out+=',';out+=values[i];}return out+']';
}
J number(std::size_t value){return std::to_string(value);}
class Emitter {
  const ast::TranslationUnit& unit_;
  const LoweredModule& lowered_;
  const AbiRecordOptions& options_;
  std::uint32_t primary_;
  std::map<std::uint32_t,std::string> symbols_;
  std::map<std::uint32_t,const ClassMetadata*> classes_;
  std::map<std::uint32_t,J> provided_,needed_;
  std::set<std::uint32_t> classesNeeded_;
  const ast::Decl& declaration(std::uint32_t id) const {
    if(!id||id>unit_.declarations.size())throw std::invalid_argument("ABI declaration identity is out of range");
    return unit_.declarations[id-1];
  }
  const ast::Module& module(std::uint32_t id) const {
    if(!id||id>unit_.modules.size())throw std::invalid_argument("ABI module identity is out of range");
    return unit_.modules[id-1];
  }
  std::string qualified(std::uint32_t id) const {
    const auto& d=declaration(id);const auto& m=module(d.module.value);
    return m.package_name+"::"+m.module_name+"::"+d.name;
  }
  J owner(const ast::Decl& declaration_) const {
    return declaration_.owner_class?quote(qualified(declaration_.owner_class->value)):"null";
  }
  J type(ast::TypeId id) const {
    if(!id.value||id.value>unit_.types.size())throw std::invalid_argument("ABI type identity is out of range");
    const auto& t=unit_.types[id.value-1];
    if(auto* b=std::get_if<ast::BuiltinType>(&t)){
      static const char* names[]={"void","bool","char","int","float","string"};return quote(names[static_cast<unsigned>(b->kind)]);
    }
    if(auto* c=std::get_if<ast::ClassType>(&t))return object({{"class",quote(qualified(c->declaration.value))}});
    if(auto* a=std::get_if<ast::FixedArrayType>(&t)){
      std::vector<J> dimensions;for(auto d:a->dimensions)dimensions.push_back(number(d));
      return object({{"array",type(a->element)},{"dimensions",array(dimensions)}});
    }
    if(auto* a=std::get_if<ast::ArrayParameterType>(&t))return object({{"array-parameter",a->element?type(*a->element):"null"}});
    if(auto* task=std::get_if<ast::TaskType>(&t))return object({{"task-result",type(task->result)}});
    return object({{"stream-element",type(std::get<ast::StreamType>(t).element)}});
  }
  static const char* execution(ast::ExecutionKind kind) {
    return kind==ast::ExecutionKind::Sync?"sync":kind==ast::ExecutionKind::Async?"async":"stream";
  }
  J parameter(const ast::VariableDecl& variable) const {
    static const char* modes[]={"value","mutable-alias","readonly-alias","call-readonly-alias"};
    return object({{"mode",quote(modes[static_cast<unsigned>(variable.binding)])},{"type",type(variable.type)}});
  }
  J params(const ast::FunctionDecl& function) const {
    std::vector<J> result;
    for(auto id:function.parameters)result.push_back(parameter(std::get<ast::VariableDecl>(declaration(id.value).payload)));
    return array(result);
  }
  J identity(std::uint32_t id,const char* kind) const {
    const auto& d=declaration(id);const auto& m=module(d.module.value);
    if(std::string(kind)=="function"){
      const auto& f=std::get<ast::FunctionDecl>(d.payload);
      return object({{"kind",quote(kind)},{"package",quote(m.package_name)},{"module",quote(m.module_name)},
          {"owner",owner(d)},{"name",quote(d.name)},{"execution",quote(execution(f.execution))},{"params",params(f)}});
    }
    return object({{"kind",quote(kind)},{"package",quote(m.package_name)},{"module",quote(m.module_name)},
        {"owner",owner(d)},{"name",quote(d.name)}});
  }
  const ir::Function& function(const std::string& symbol) const {
    for(const auto& f:lowered_.module->functions())if(f->name()==symbol)return *f;
    throw std::invalid_argument("ABI function no longer exists after passes: "+symbol);
  }
  const ir::GlobalVariable& global(const std::string& symbol) const {
    for(const auto& g:lowered_.module->globals())if(g->name()==symbol)return *g;
    throw std::invalid_argument("ABI storage no longer exists after passes: "+symbol);
  }
  J physicalType(const ir::Type& t) const {
    if(t.isVoid())return quote("void");
    if(t.isInteger())return quote("i"+std::to_string(t.bits()));
    if(t.kind()==ir::TypeKind::Double)return quote("double");
    if(t.kind()==ir::TypeKind::Pointer)return quote("ptr");
    if(t.kind()==ir::TypeKind::Structure){std::vector<J> fields;for(std::size_t i=0;i<t.elementCount();++i)fields.push_back(physicalType(t.elementType(i)));return object({{"struct",array(fields)}});}
    if(t.kind()==ir::TypeKind::Array)return object({{"array",physicalType(t.elementType(0))},{"length",number(t.elementCount())}});
    throw std::invalid_argument("unsupported ABI physical type");
  }
  J physicalValue(const ir::Type& t,bool zeroext=false) const {
    return object({{"type",physicalType(t)},{"attributes",zeroext?"[\"zeroext\"]":"[]"}});
  }
  J physical(const ir::Function& f,bool runtime=false) const {
    std::vector<J> params_;
    for(const auto& a:f.arguments()) {
      const auto& t=a->type();
      // Canonical Runtime C bridge: LLVM literal String arguments and the
      // matching C declarations both use these two SysV integer eightbytes.
      if(runtime && t.kind()==ir::TypeKind::Structure && t.elementCount()==2 &&
          t.elementType(0).kind()==ir::TypeKind::Pointer && t.elementType(1).isInteger() && t.elementType(1).bits()==64) {
        params_.push_back(physicalValue(t.elementType(0)));params_.push_back(physicalValue(t.elementType(1)));
      } else params_.push_back(physicalValue(t,a->zeroExtend()));
    }
    return object({{"params",array(params_)},{"result",physicalValue(f.returnType(),f.returnZeroExtend())}});
  }
  J functionContract(std::uint32_t id) const {
    const auto& d=declaration(id);const auto& f=std::get<ast::FunctionDecl>(d.payload);
    auto found=symbols_.find(id);if(found==symbols_.end())throw std::invalid_argument("function lacks actual lowered symbol");
    static const char* modes[]={"value","mutable-borrow","readonly-borrow"};
    return object({{"symbol",quote(found->second)},{"cc",quote("sysv-amd64")},{"execution",quote(execution(f.execution))},
        {"receiver",d.owner_class && f.self_parameter?object({{"class",quote(qualified(d.owner_class->value))}}):"null"},
        {"params",params(f)},{"result",object({{"mode",quote(modes[static_cast<unsigned>(f.result.mode)])},{"type",type(f.result.type)}})},
        {"physical",physical(function(found->second))}});
  }
  std::pair<std::size_t,std::size_t> storage(const ir::Type& t) const {
    if(t.isInteger()){auto size=std::size_t((t.bits()+7)/8);return {size,std::min<std::size_t>(size,8)};}
    if(t.kind()==ir::TypeKind::Pointer||t.kind()==ir::TypeKind::Double)return {8,8};
    if(t.kind()==ir::TypeKind::Array){auto element=storage(t.elementType(0));return {element.first*t.elementCount(),element.second};}
    if(t.kind()==ir::TypeKind::Structure){std::size_t size=0,alignment=1;for(std::size_t i=0;i<t.elementCount();++i){auto field=storage(t.elementType(i));size=(size+field.second-1)/field.second*field.second+field.first;alignment=std::max(alignment,field.second);}return {(size+alignment-1)/alignment*alignment,alignment};}
    throw std::invalid_argument("unsupported ABI storage type");
  }
  J entity(std::uint32_t id) const {
    const auto& d=declaration(id);
    if(std::holds_alternative<ast::FunctionDecl>(d.payload))return object({{"identity",identity(id,"function")},{"contract",functionContract(id)}});
    if(auto* variable=std::get_if<ast::VariableDecl>(&d.payload)){
      const auto& g=global(symbols_.at(id));auto layout=storage(g.valueType());
      return object({{"identity",identity(id,"storage")},{"contract",object({{"symbol",quote(g.name())},{"type",type(variable->type)},
        {"size",number(layout.first)},{"alignment",number(layout.second)},{"writable",g.isConstant()?"false":"true"}})}});
    }
    auto found=classes_.find(id);if(found==classes_.end())throw std::invalid_argument("required class layout was not materialized");
    const auto& c=*found->second;const auto& declaration_=std::get<ast::ClassDecl>(d.payload);
    std::vector<FieldLayout> fields=c.fields;
    std::sort(fields.begin(),fields.end(),[](const auto& a,const auto& b){return std::tie(a.offset,a.declaration)<std::tie(b.offset,b.declaration);});
    std::vector<J> rows,slots;
    for(const auto& field:fields){const auto& fd=declaration(field.declaration);const auto& v=std::get<ast::VariableDecl>(fd.payload);
      rows.push_back(object({{"owner",quote(fd.owner_class?qualified(fd.owner_class->value):qualified(id))},{"name",quote(fd.name)},{"type",type(v.type)},{"offset",number(field.offset)}}));}
    for(const auto& method:c.methods)slots.push_back(object({{"index",number(method.slot)},{"symbol",quote(method.symbol)},{"contract",functionContract(method.declaration)}}));
    return object({{"identity",identity(id,"class-layout")},{"contract",object({{"base",declaration_.base?identity(declaration_.base->declaration.value,"class-layout"):"null"},
        {"size",number(c.size)},{"alignment",number(c.alignment)},{"vptr-offset","0"},{"vtable-header-bytes","24"},{"fields",array(rows)},{"slots",array(slots)}})}});
  }
  void requireClass(std::uint32_t id) {
    if(!classesNeeded_.insert(id).second)return;
    const auto& d=declaration(id);const auto& c=std::get<ast::ClassDecl>(d.payload);
    if(d.module.value!=primary_)needed_[id]=entity(id);
    if(c.base)requireClass(c.base->declaration.value);
  }
  J location(ast::SourceSpan source) const {
    if(!source.file.value||source.file.value>unit_.files.size())return "null";
    const auto& file=unit_.files[source.file.value-1];if(source.begin>source.end||source.end>file.utf8_content.size())return "null";
    auto point=[&](std::size_t offset){std::size_t line=1,column=1;for(std::size_t i=0;i<offset;++i){auto c=static_cast<unsigned char>(file.utf8_content[i]);if(c=='\n'){++line;column=1;}else if((c&0xc0)!=0x80)++column;}return object({{"byte",number(offset)},{"line",number(line)},{"column",number(column)}});};
    return object({{"path",quote(file.display_path)},{"start",point(source.begin)},{"end",point(source.end)}});
  }
public:
  Emitter(const ast::TranslationUnit& unit,const LoweredModule& lowered,const AbiRecordOptions& options)
      :unit_(unit),lowered_(lowered),options_(options),primary_(unit.primary_modules.empty()?0:unit.primary_modules[0].value){}
  J run() {
    if(unit_.primary_modules.size()!=1)throw std::invalid_argument("one primary module is required per ABI object; select the existing primary_modules before lowering");
    if(options_.package_origin.empty()||options_.package_version.empty())throw std::invalid_argument("ABI package origin and version must be explicit");
    const auto& primary=module(primary_);
    for(const auto& e:lowered_.exports)if(e.symbol!="main")symbols_[e.declaration]=e.symbol;
    for(const auto& e:lowered_.imports)symbols_[e.declaration]=e.symbol;
    for(const auto& c:lowered_.classes){classes_[c.declaration]=&c;for(const auto& m:c.methods)symbols_[m.declaration]=m.symbol;}
    for(const auto& e:lowered_.exports)if(e.symbol!="main" && declaration(e.declaration).module.value==primary_)provided_[e.declaration]=entity(e.declaration);
    for(const auto& e:lowered_.imports){
      bool used=false;for(const auto& f:lowered_.module->functions())if(f->name()==e.symbol)used=!f->uses().empty();
      for(const auto& g:lowered_.module->globals())if(g->name()==e.symbol)used=!g->uses().empty();
      if(used)needed_[e.declaration]=entity(e.declaration);
    }
    for(const auto& c:lowered_.classes)if(declaration(c.declaration).module.value==primary_){provided_[c.declaration]=entity(c.declaration);requireClass(c.declaration);}
    for(const auto& use:lowered_.abi_uses)if(std::holds_alternative<ast::ClassDecl>(declaration(use.declaration).payload))requireClass(use.declaration);
    std::vector<J> uses,provided,needed,runtime;
    for(const auto& use:lowered_.abi_uses)if(needed_.count(use.declaration)) {
      const auto& d=declaration(use.declaration);const char* kind=std::holds_alternative<ast::ClassDecl>(d.payload)?"class-layout":std::holds_alternative<ast::FunctionDecl>(d.payload)?"function":"storage";
      uses.push_back(object({{"id",identity(use.declaration,kind)},{"operation",quote(use.operation)},
          {"member",use.slot?number(*use.slot):use.member.empty()?"null":quote(use.member)},{"location",location(use.source)}}));
    }
    for(const auto& item:provided_)provided.push_back(item.second);
    for(const auto& item:needed_)needed.push_back(item.second);
    for(const auto& f:lowered_.module->functions())if(f->isDeclaration() && !f->uses().empty() && f->name().rfind("__nova_",0)==0)
      runtime.push_back(object({{"symbol",quote(f->name())},{"physical",physical(*f,true)}}));
    J entry="null";
    for(const auto& e:lowered_.exports)if(e.symbol=="main"){
      const auto& f=std::get<ast::FunctionDecl>(declaration(e.declaration).payload);
      entry=object({{"id",identity(e.declaration,"function")},{"symbol",quote(symbols_.at(e.declaration))},
          {"execution",quote(execution(f.execution))},{"params",params(f)},{"result",quote("int")},{"c-adapter",quote("main")}});
    }
    J runtimeRequirement=object({{"family",quote("nova-runtime-v1")},{"minimum-version",quote(options_.runtime_minimum)}});
    J target=object({{"profile",quote("x86_64-linux-gnu")},{"os",quote("linux")},{"arch",quote("x86_64")},{"environment",quote("gnu")},
        {"cpu-features","[]"},{"minimum-os",quote(options_.minimum_os)},{"minimum-libc",quote(options_.minimum_libc)},
        {"abi",quote("nvc-nova-2.0-elf-v1")},{"runtime",runtimeRequirement}});
    return object({{"schema","1"},{"requires","[\"nvc-2.0-static-link\"]"},{"abi",quote("nvc-nova-2.0-elf-v1")},{"target",target},{"runtime",runtimeRequirement},
        {"package",object({{"origin",quote(options_.package_origin)},{"namespace",quote(primary.package_name)},{"name",quote(primary.package_name)},{"version",quote(options_.package_version)}})},
        {"series",quote("v1")},{"variant",quote("default")},{"interface-digests","[]"},{"provides",array(provided)},{"needs",array(needed)},{"initialization","[]"},
        {"extensions",object({{"nvc-2.0-static-link",object({{"semantic-baseline",quote(semanticBaseline)},{"triple",quote(lowered_.module->target().triple)},
            {"data-layout",quote(backendDataLayout)},{"module",quote(primary.module_name)},{"entry",entry},{"uses",array(uses)},{"runtime-requirements",array(runtime)}})}})}})+"\n";
  }
};
} // namespace
diagnostics::Result<std::string> emitAbiDeclarations(const ast::TranslationUnit& unit,const LoweredModule& module_,const AbiRecordOptions& options) {
  try{return Emitter(unit,module_,options).run();}
  catch(const std::exception& error){diagnostics::Registry registry;return diagnostics::Failure((diagnostics::DiagnosticBuilder(registry.get("lowering_runtime_abi"))<<error.what()).build());}
}
} // namespace nvc::lowering
