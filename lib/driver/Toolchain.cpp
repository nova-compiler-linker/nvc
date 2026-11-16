#include "nvc/driver/Toolchain.h"
#include <cerrno>
#include <fstream>
#include <stdexcept>
#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
namespace nvc::driver {
namespace {
void write(const std::filesystem::path& path,const std::string& value) {
  std::ofstream stream(path,std::ios::binary);stream<<value;stream.close();
  if(!stream)throw std::runtime_error("cannot write toolchain artifact: "+path.string());
}
std::string read(const std::filesystem::path& path) {
  std::ifstream stream(path,std::ios::binary);
  if(!stream)throw std::runtime_error("cannot read tool response: "+path.string());
  std::string text;
  char buffer[4096];
  while(stream.read(buffer,sizeof(buffer)) || stream.gcount()) {
    if(text.size()+static_cast<std::size_t>(stream.gcount())>16*1024*1024)
      throw std::runtime_error("tool response exceeds 16 MiB");
    text.append(buffer,static_cast<std::size_t>(stream.gcount()));
  }
  if(!stream.eof())throw std::runtime_error("cannot finish tool response: "+path.string());
  return text;
}
#ifndef _WIN32
class Workspace {
public:
  std::filesystem::path path;
  bool keep=false;
  explicit Workspace(const std::optional<std::filesystem::path>& selected) {
    if(selected) {
      path=std::filesystem::absolute(*selected);keep=true;
      if(::mkdir(path.c_str(),0700)!=0)throw std::runtime_error("save-temps directory must be new and its parent must exist: "+path.string());
    } else {
      auto pattern=(std::filesystem::temp_directory_path()/"nvc-link-XXXXXX").string();
      std::vector<char> name(pattern.begin(),pattern.end());name.push_back('\0');
      auto* created=::mkdtemp(name.data());
      if(!created)throw std::runtime_error("cannot create private toolchain directory");
      path=created;
    }
  }
  ~Workspace(){if(!keep){std::error_code error;std::filesystem::remove_all(path,error);}}
};
std::string invoke(const std::filesystem::path& tool,const std::vector<std::string>& arguments,
                   const std::filesystem::path& response) {
  std::string executable=std::filesystem::absolute(tool).string();
  std::vector<std::string> storage{executable};storage.insert(storage.end(),arguments.begin(),arguments.end());
  std::vector<char*> argv;for(auto& value:storage)argv.push_back(value.data());argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  if(posix_spawn_file_actions_init(&actions)!=0)throw std::runtime_error("cannot initialize tool process");
  int prepared=posix_spawn_file_actions_addopen(&actions,STDOUT_FILENO,response.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0600);
  pid_t child=0;
  int started=prepared?prepared:posix_spawn(&child,executable.c_str(),&actions,nullptr,argv.data(),environ);
  posix_spawn_file_actions_destroy(&actions);
  if(started)throw std::runtime_error("cannot start tool: "+executable+" (error "+std::to_string(started)+")");
  int status=0;
  while(waitpid(child,&status,0)<0)if(errno!=EINTR)throw std::runtime_error("cannot wait for tool: "+executable);
  auto text=read(response);
  if(!WIFEXITED(status)||WEXITSTATUS(status)!=0)
    throw std::runtime_error("tool failed: "+executable+"\n"+text);
  return text;
}
#endif
} // namespace
std::string buildExecutable(const CompilationBatch& compilation,const ExecutableOptions& options) {
#ifdef _WIN32
  (void)compilation;(void)options;
  throw std::runtime_error("NVLD executable orchestration currently requires a POSIX host");
#else
  if(compilation.modules.empty()||options.backend.empty()||options.object_binder.empty()||options.linker.empty()||
      options.sdk.empty()||options.runtime_interface.empty()||options.output.empty()||options.root_package.empty())
    throw std::invalid_argument("executable mode requires modules and explicit backend, NVLD tools, SDK, Runtime interface, output and root package");
  // Capture absolute inputs before creating a private workspace. Never chdir.
  auto absolute=[](const std::filesystem::path& p){return std::filesystem::absolute(p).string();};
  Workspace workspace(options.save_temps);
  std::vector<std::string> linkArguments{"--sdk",absolute(options.sdk),"--root-package",options.root_package,"--output",absolute(options.output)};
  for(std::size_t i=0;i<compilation.modules.size();++i) {
    const auto& module=compilation.modules[i];
    if(module.artifact.abi_declarations.empty())throw std::invalid_argument("module lacks semantic ABI declarations");
    auto prefix=workspace.path/("module-"+std::to_string(i));
    auto ir=prefix.string()+".ll",record=prefix.string()+".abi.json",object=prefix.string()+".o",bound=prefix.string()+".bound.o";
    write(ir,module.artifact.llvm_ir);write(record,module.artifact.abi_declarations);write(prefix.string()+".manifest.json",module.artifact.manifest);
    invoke(options.backend,{"--input",ir,"--output",object,"--emit","obj"},prefix.string()+".backend-response.json");
    invoke(options.object_binder,{"--declarations","--runtime-interface",absolute(options.runtime_interface),object,record,bound},prefix.string()+".bind-response.json");
    linkArguments.insert(linkArguments.end(),{"--application",bound});
  }
  for(const auto& p:options.package_objects)linkArguments.insert(linkArguments.end(),{"--package",absolute(p)});
  for(const auto& p:options.native_objects)linkArguments.insert(linkArguments.end(),{"--native",absolute(p)});
  if(options.cache_directory)linkArguments.insert(linkArguments.end(),{"--cache-directory",absolute(*options.cache_directory)});
  if(options.map)linkArguments.insert(linkArguments.end(),{"--map",absolute(*options.map)});
  if(options.trace)linkArguments.insert(linkArguments.end(),{"--trace",absolute(*options.trace)});
  return invoke(options.linker,linkArguments,workspace.path/"link-response.json");
#endif
}
} // namespace nvc::driver
