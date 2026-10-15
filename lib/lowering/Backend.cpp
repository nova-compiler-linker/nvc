#include "nvc/lowering/Lowering.h"
#include <sstream>
#include <stdexcept>

namespace nvc::lowering {
namespace {
std::string quote(const std::string& value) {
  const char* hex="0123456789abcdef";std::string result="\"";
  for(unsigned char c:value) {
    if(c=='"'||c=='\\'){result+='\\';result+=static_cast<char>(c);}
    else if(c<32){result+="\\u00";result+=hex[c>>4];result+=hex[c&15];}
    else result+=static_cast<char>(c);
  }
  return result+'"';
}
}
std::string emitBackendManifest(const LoweredModule& result) {
  if(!result.module)throw std::invalid_argument("manifest requires an owned IR module");
  const auto& module=*result.module;std::ostringstream out;
  out<<"{\"schema\":1,\"llvm_ir_version\":18,\"semantic_baseline\":"<<quote(semanticBaseline)
     <<",\"runtime_abi\":"<<quote(result.runtime_abi)<<",\"target\":"<<quote(module.target().triple)
     <<",\"data_layout\":"<<quote(module.target().data_layout)<<",\"runtime_requirements\":[";
  bool first=true;
  for(const auto& requirement:result.requirements) {
    bool used=false;for(const auto& function:module.functions())if(function->name()==requirement.symbol&&function->isDeclaration())used=true;
    if(!used)continue;
    if(!first)out<<',';first=false;
    out<<"{\"symbol\":"<<quote(requirement.symbol)<<",\"signature\":"<<quote(requirement.signature)<<",\"contract\":"<<quote(requirement.semantic_contract)<<'}';
  }
  out<<"],\"exports\":[";first=true;
  for(const auto& symbol:result.exports){if(!first)out<<',';first=false;out<<"{\"declaration\":"<<symbol.declaration<<",\"symbol\":"<<quote(symbol.symbol)<<",\"signature\":"<<quote(symbol.signature)<<'}';}
  out<<"],\"classes\":[";first=true;
  for(const auto& c:result.classes) {
    if(!first)out<<',';first=false;
    out<<"{\"declaration\":"<<c.declaration<<",\"name\":"<<quote(c.name)<<",\"size\":"<<c.size<<",\"alignment\":"<<c.alignment<<",\"vtable_header_bytes\":24,\"fields\":[";
    for(std::size_t i=0;i<c.fields.size();++i){if(i)out<<',';const auto& f=c.fields[i];out<<"{\"declaration\":"<<f.declaration<<",\"name\":"<<quote(f.name)<<",\"type\":"<<quote(f.type)<<",\"offset\":"<<f.offset<<'}';}
    out<<"],\"methods\":[";
    for(std::size_t i=0;i<c.methods.size();++i){if(i)out<<',';const auto& m=c.methods[i];out<<"{\"declaration\":"<<m.declaration<<",\"name\":"<<quote(m.name)<<",\"slot\":"<<m.slot<<",\"symbol\":"<<quote(m.symbol)<<",\"signature\":"<<quote(m.signature)<<'}';}
    out<<"]}";
  }
  return out.str()+"]}\n";
}
} // namespace nvc::lowering
