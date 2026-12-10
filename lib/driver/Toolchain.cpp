#include "nvc/driver/Toolchain.h"
#include <cerrno>
#include <fstream>
#include <stdexcept>
#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/file.h>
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
  explicit Workspace(const std::optional<std::filesystem::path>& selected,
      const std::optional<std::filesystem::path>& parent={}) {
    if(selected) {
      path=std::filesystem::absolute(*selected);keep=true;
      if(::mkdir(path.c_str(),0700)!=0)throw std::runtime_error("save-temps directory must be new and its parent must exist: "+path.string());
    } else {
      auto pattern=((parent?*parent:std::filesystem::temp_directory_path())/"nvc-link-XXXXXX").string();
      std::vector<char> name(pattern.begin(),pattern.end());name.push_back('\0');
      auto* created=::mkdtemp(name.data());
      if(!created)throw std::runtime_error("cannot create private toolchain directory");
      path=created;
    }
  }
  ~Workspace(){if(!keep){std::error_code error;std::filesystem::remove_all(path,error);}}
};
class BuildDirectory {
  int directory_=-1,lock_=-1;
  void close() noexcept {
    if(lock_>=0)::close(lock_);
    if(directory_>=0)::close(directory_);
    lock_=directory_=-1;
  }
public:
  std::optional<std::filesystem::path> path;
  explicit BuildDirectory(const std::optional<std::filesystem::path>& selected) {
    if(!selected)return;
    path=std::filesystem::absolute(*selected);
    if(::mkdir(path->c_str(),0700)!=0 && errno!=EEXIST)
      throw std::runtime_error("cannot create persistent build directory: "+path->string());
    directory_=::open(path->c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    struct stat info{};
    if(directory_<0 || ::fstat(directory_,&info)!=0 || info.st_uid!=::geteuid() || (info.st_mode&0077)) {
      close();throw std::runtime_error("build directory must be an owned private directory (mode 0700)");
    }
    lock_=::openat(directory_,".nvc-build.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
    if(lock_<0 || ::fstat(lock_,&info)!=0 || !S_ISREG(info.st_mode) || info.st_uid!=::geteuid() || info.st_nlink!=1 ||
        ::flock(lock_,LOCK_EX|LOCK_NB)!=0) {
      close();throw std::runtime_error("build directory is locked or its lock file is unsafe");
    }
  }
  ~BuildDirectory(){close();}
  BuildDirectory(const BuildDirectory&)=delete;
  BuildDirectory& operator=(const BuildDirectory&)=delete;
};
bool aliases(const std::filesystem::path& a,const std::filesystem::path& b) {
  if(std::filesystem::weakly_canonical(a)==std::filesystem::weakly_canonical(b))return true;
  std::error_code error;return std::filesystem::equivalent(a,b,error)&&!error;
}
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
std::string buildObject(const Compilation& compilation, const ObjectOptions& options) {
#ifdef _WIN32
  (void)compilation;(void)options;
  throw std::runtime_error("native object emission currently requires a POSIX host");
#else
  if (options.backend.empty() || options.output.empty())
    throw std::invalid_argument("object mode requires an explicit backend and output");
  if (options.optimization < 0 || options.optimization > 3)
    throw std::invalid_argument("object backend optimization must be 0..3");
  Workspace workspace(std::nullopt);
  auto ir = workspace.path / "module.ll";
  write(ir, compilation.artifact.llvm_ir);
  auto object = std::filesystem::absolute(options.output);
  return invoke(options.backend,
                {"--input", ir.string(), "--output", object.string(), "--emit", "obj",
                 "--opt", std::to_string(options.optimization)},
                workspace.path / "backend-response.json");
#endif
}
std::string buildExecutable(const CompilationBatch& compilation, const ExecutableOptions& options) {
#ifdef _WIN32
  (void)compilation;(void)options;
  throw std::runtime_error("NVLD executable orchestration currently requires a POSIX host");
#else
  if(compilation.modules.empty()||options.backend.empty()||options.object_binder.empty()||options.linker.empty()||
      options.sdk.empty()||options.runtime_interface.empty()||options.output.empty()||options.root_package.empty())
    throw std::invalid_argument("executable mode requires modules and explicit backend, NVLD tools, SDK, Runtime interface, output and root package");
  if (options.optimization < 0 || options.optimization > 3)
    throw std::invalid_argument("executable backend optimization must be 0..3");
  // Capture absolute inputs before creating a private workspace. Never chdir.
  auto absolute=[](const std::filesystem::path& p){return std::filesystem::absolute(p).string();};
  if(options.save_temps && options.build_directory)
    throw std::invalid_argument("save-temps and build-directory are mutually exclusive");
  BuildDirectory persistent(options.build_directory);
  Workspace workspace(options.save_temps,persistent.path);
  std::vector<std::pair<std::filesystem::path,std::filesystem::path>> pendingObjects;
  std::vector<std::filesystem::path> protectedPaths=options.protected_inputs;
  for(const auto& p:{options.backend,options.object_binder,options.linker,options.sdk,options.runtime_interface,options.output})protectedPaths.push_back(p);
  if(options.map)protectedPaths.push_back(*options.map);
  if(options.trace)protectedPaths.push_back(*options.trace);
  protectedPaths.insert(protectedPaths.end(),options.package_objects.begin(),options.package_objects.end());
  protectedPaths.insert(protectedPaths.end(),options.native_objects.begin(),options.native_objects.end());
  std::vector<std::string> linkArguments{"--sdk",absolute(options.sdk),"--root-package",options.root_package,"--output",absolute(options.output)};
  for(std::size_t i=0;i<compilation.modules.size();++i) {
    const auto& module=compilation.modules[i];
    if(module.artifact.abi_declarations.empty())throw std::invalid_argument("module lacks semantic ABI declarations");
    auto prefix=workspace.path/("module-"+std::to_string(i));
    auto ir=prefix.string()+".ll",record=prefix.string()+".abi.json",object=prefix.string()+".o",bound=prefix.string()+".bound.o";
    write(ir,module.artifact.llvm_ir);write(record,module.artifact.abi_declarations);write(prefix.string()+".manifest.json",module.artifact.manifest);
    invoke(options.backend,{"--input",ir,"--output",object,"--emit","obj","--opt",std::to_string(options.optimization)},prefix.string()+".backend-response.json");
    invoke(options.object_binder,{"--declarations","--runtime-interface",absolute(options.runtime_interface),object,record,bound},prefix.string()+".bind-response.json");
    std::filesystem::path selected=bound;
    if(persistent.path) {
      selected=*persistent.path/("module-"+std::to_string(i)+".bound.o");
      for(const auto& input:protectedPaths)if(aliases(selected,input))
        throw std::invalid_argument("persistent object output aliases an input or final product: "+selected.string());
      pendingObjects.push_back({bound,selected});
    }
    linkArguments.insert(linkArguments.end(),{"--application",selected.string()});
  }
  if(!pendingObjects.empty()) {
    // Let NVLD inspect the explicit SDK, including CRT/archive paths which the
    // compiler does not parse. This must happen before replacing stable objects.
    std::vector<std::string> preflight{"--sdk",absolute(options.sdk),"--root-package",options.root_package,"--output",absolute(options.output)};
    for(const auto& pair:pendingObjects)preflight.insert(preflight.end(),{"--application",pair.first.string(),"--check-output",pair.second.string()});
    for(const auto& p:options.package_objects)preflight.insert(preflight.end(),{"--package",absolute(p)});
    for(const auto& p:options.native_objects)preflight.insert(preflight.end(),{"--native",absolute(p)});
    invoke(options.linker,preflight,workspace.path/"preflight-response.json");
  }
  // Publish only after all modules bind and the SDK path check succeeds.
  for(const auto& pair:pendingObjects)std::filesystem::rename(pair.first,pair.second);
  for(const auto& p:options.package_objects)linkArguments.insert(linkArguments.end(),{"--package",absolute(p)});
  for(const auto& p:options.native_objects)linkArguments.insert(linkArguments.end(),{"--native",absolute(p)});
  if(options.cache_directory)linkArguments.insert(linkArguments.end(),{"--cache-directory",absolute(*options.cache_directory)});
  if(options.map)linkArguments.insert(linkArguments.end(),{"--map",absolute(*options.map)});
  if(options.trace)linkArguments.insert(linkArguments.end(),{"--trace",absolute(*options.trace)});
  return invoke(options.linker,linkArguments,workspace.path/"link-response.json");
#endif
}
} // namespace nvc::driver
