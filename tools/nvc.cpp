#include "nvc/driver/Compiler.h"
#include "nvc/driver/Toolchain.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#endif

namespace {
void write(const std::string& path, const std::string& text) {
  std::ofstream stream(path, std::ios::binary);
  if (!stream) throw std::runtime_error("cannot open output: " + path);
  stream << text;
  stream.close();
  if (!stream) throw std::runtime_error("cannot write output: " + path);
}
std::vector<std::string> defaultExecutablePasses() {
  // Executable builds need a usable optimization pipeline by default.  The
  // list is conservative: every transformation preserves trap, allocation,
  // call-order and source-location semantics, and `verify` closes the pass set.
  return {"mem2reg", "sroa", "instcombine", "simplifycfg", "sccp", "gvn",
          "dce", "licm", "indvars", "loop-unroll", "reassociate", "inline",
          "function-attrs", "ipsccp", "globalopt", "globaldce",
          "strip-dead-prototypes", "verify"};
}
}
int main(int argc, char** argv) {
#ifdef _WIN32
  // Preserve the exact IR bytes used by the delivery manifest fingerprint.
  if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
#endif
  try {
    nova::FrontendOptions frontend;
    nvc::lowering::LoweringOptions lowering;
    std::vector<std::string> passes;
    std::string output, manifest, abiRecord, abiOrigin, abiVersion;
    std::optional<std::string> primaryModule;
    nvc::driver::ExecutableOptions executable;
    std::string emit="ir";
    int backend_opt=0;
    bool backend_opt_set=false;
    for (int i = 1; i < argc; ++i) {
      std::string option = argv[i];
      auto value = [&]() -> std::string {
        if (++i == argc) throw std::invalid_argument("missing value for " + option);
        return argv[i];
      };
      if (option == "--target") lowering.target.triple = value();
      else if (option == "--data-layout") lowering.target.data_layout = value();
      else if (option == "--package") frontend.packageName = value();
      else if (option == "--manifest") manifest = value();
      else if (option == "--abi-declarations") abiRecord = value();
      else if (option == "--abi-package-origin") abiOrigin = value();
      else if (option == "--abi-package-version") abiVersion = value();
      else if (option == "--emit=exe") emit="exe";
      else if (option == "--emit=obj") emit="obj";
      else if (option == "--emit=ir") emit="ir";
      else if (option == "--backend") executable.backend=value();
      else if (option == "--backend-opt") {
        auto text=value();
        try { backend_opt=std::stoi(text); } catch(const std::exception&) { throw std::invalid_argument("--backend-opt must be 0, 1, 2, or 3"); }
        if(backend_opt<0||backend_opt>3) throw std::invalid_argument("--backend-opt must be 0, 1, 2, or 3");
        backend_opt_set=true; executable.optimization=backend_opt;
      }
      else if (option == "--nvld-object-bind") executable.object_binder=value();
      else if (option == "--nvld-compiler-link") executable.linker=value();
      else if (option == "--sdk") executable.sdk=value();
      else if (option == "--runtime-interface") executable.runtime_interface=value();
      else if (option == "--build-directory") executable.build_directory=value();
      else if (option == "--save-temps") executable.save_temps=value();
      else if (option == "--link-cache-directory") executable.cache_directory=value();
      else if (option == "--link-map") executable.map=value();
      else if (option == "--link-trace") executable.trace=value();
      else if (option == "--link-package") executable.package_objects.push_back(value());
      else if (option == "--link-native") executable.native_objects.push_back(value());
      else if (option == "--primary-module") primaryModule = value();
      else if (option == "-o" || option == "--output") output = value();
      else if (option == "--pass") passes.push_back(value());
      else if (option == "--entrypoint") lowering.emit_entrypoint = true;
      else if (option == "--verify-each") lowering.verify_each_pass = true;
      else if (option == "--help" || option == "-h") {
        std::cout << "usage: nvc --target x86_64-unknown-linux-gnu [--emit=ir|obj|exe] [--entrypoint] [-o FILE] [--manifest FILE.json] [--primary-module NAME] [--abi-declarations FILE.json --abi-package-origin ORIGIN --abi-package-version VERSION] [--pass NAME] [--package NAME] FILE.nova...\n";
        std::cout << "object mode: --emit=obj -o FILE --backend FILE [--backend-opt 0|1|2|3] [--pass NAME] FILE.nova...\n";
        std::cout << "executable mode: --emit=exe -o FILE --abi-package-origin ORIGIN --abi-package-version VERSION --backend FILE --nvld-object-bind FILE --nvld-compiler-link FILE --sdk FILE --runtime-interface FILE [--save-temps NEW_DIR|--build-directory DIR] [--backend-opt 0|1|2|3] [--link-package OBJ] [--link-native OBJ] [--link-cache-directory DIR] [--link-map FILE] [--link-trace FILE]\n";
        return 0;
      } else if (!option.empty() && option[0] == '-') throw std::invalid_argument("unknown option: " + option);
      else frontend.inputFiles.push_back(option);
    }
    if (frontend.inputFiles.empty() || lowering.target.triple.empty())
      throw std::invalid_argument("source files and an explicit --target are required; see --help");
    if(emit=="exe") {
      if(!manifest.empty()||!abiRecord.empty())throw std::invalid_argument("executable mode stores per-module artifacts with --save-temps; --manifest and --abi-declarations require IR mode");
      if(output.empty()||executable.backend.empty()||executable.object_binder.empty()||executable.linker.empty()||executable.sdk.empty()||executable.runtime_interface.empty())
        throw std::invalid_argument("executable mode requires output, backend, both NVLD tools, SDK and Runtime interface");
      if(!backend_opt_set) executable.optimization=2;
      if(passes.empty()) passes=defaultExecutablePasses();
      executable.output=output;executable.root_package=frontend.packageName;lowering.emit_entrypoint=true;
    } else if(emit=="obj") {
      if(backend_opt_set && (backend_opt<0||backend_opt>3)) throw std::invalid_argument("--backend-opt must be 0, 1, 2, or 3");
      if(output.empty()||executable.backend.empty()) throw std::invalid_argument("object mode requires -o FILE and --backend FILE");
      if(!manifest.empty()||!abiRecord.empty()||!executable.object_binder.empty()||!executable.linker.empty()||!executable.sdk.empty()||!executable.runtime_interface.empty()||executable.save_temps||executable.build_directory||executable.cache_directory||executable.map||executable.trace||!executable.package_objects.empty()||!executable.native_objects.empty())
        throw std::invalid_argument("object mode accepts only -o, --backend, --backend-opt and compiler options");
    } else {
      if(backend_opt_set) throw std::invalid_argument("--backend-opt requires --emit=obj");
      if(!executable.backend.empty()||!executable.object_binder.empty()||!executable.linker.empty()||!executable.sdk.empty()||!executable.runtime_interface.empty()||executable.save_temps||executable.build_directory||executable.cache_directory||executable.map||executable.trace||!executable.package_objects.empty()||!executable.native_objects.empty())
        throw std::invalid_argument("link toolchain options require --emit=exe");
      if (!output.empty() && manifest.empty()) manifest = output + ".json";
    }
    if(!abiRecord.empty()||emit=="exe") {
      if(abiOrigin.empty()||abiVersion.empty())throw std::invalid_argument("ABI declarations require explicit package origin and version");
      lowering.abi_record=nvc::lowering::AbiRecordOptions{abiOrigin,abiVersion};
    } else if(!abiOrigin.empty()||!abiVersion.empty())throw std::invalid_argument("ABI identity options require --abi-declarations");
    // All requested products are distinct from source identities, including hard links.
    auto aliases=[](const std::string& a,const std::string& b) {
      if(std::filesystem::weakly_canonical(a)==std::filesystem::weakly_canonical(b))return true;
      std::error_code error;return std::filesystem::equivalent(a,b,error)&&!error;
    };
    std::vector<std::string> protectedInputs=frontend.inputFiles;
    for(const auto& path:{executable.backend,executable.object_binder,executable.linker,executable.sdk,executable.runtime_interface})if(!path.empty())protectedInputs.push_back(path.string());
    for(const auto& path:executable.package_objects)protectedInputs.push_back(path.string());
    for(const auto& path:executable.native_objects)protectedInputs.push_back(path.string());
    std::vector<std::string> outputs;
    for(const auto& file:{output,manifest,abiRecord})if(!file.empty())outputs.push_back(file);
    if(executable.map)outputs.push_back(executable.map->string());
    if(executable.trace)outputs.push_back(executable.trace->string());
    for(std::size_t i=0;i<outputs.size();++i) {
      for(const auto& source:protectedInputs)if(aliases(outputs[i],source))throw std::invalid_argument("output aliases a source file");
      for(std::size_t j=0;j<i;++j)if(aliases(outputs[i],outputs[j]))throw std::invalid_argument("output artifacts must be distinct");
    }
    if(emit=="exe") {
      for(const auto& input:protectedInputs)executable.protected_inputs.push_back(input);
      auto batch=nvc::driver::compileModules(frontend,lowering,passes,primaryModule);
      if(!batch) {
        nvc::diagnostics::TextConsumer printer(std::cerr);nvc::diagnostics::Engine engine(printer);engine.emit(batch.error());return 1;
      }
      for(const auto& diagnostic:batch.value().frontend_diagnostics)std::cerr<<diagnostic<<'\n';
      std::cout<<nvc::driver::buildExecutable(batch.value(),executable);
      return std::cout?0:2;
    }
    auto result = nvc::driver::compile(frontend, lowering, passes, primaryModule);
    if (!result) {
      nvc::diagnostics::TextConsumer printer(std::cerr);
      nvc::diagnostics::Engine engine(printer);
      engine.emit(result.error());
      return 1;
    }
    for (const auto& diagnostic : result.value().frontend_diagnostics) std::cerr << diagnostic << '\n';
    if(emit=="obj") {
      nvc::driver::ObjectOptions object{executable.backend, output, backend_opt};
      std::cout << nvc::driver::buildObject(result.value(), object);
      return std::cout ? 0 : 2;
    }
    if (!abiRecord.empty()) write(abiRecord,result.value().artifact.abi_declarations);
    if (!manifest.empty()) write(manifest, result.value().artifact.manifest);
    if (!output.empty()) write(output, result.value().artifact.llvm_ir);
    else std::cout << result.value().artifact.llvm_ir;
    return std::cout ? 0 : 2;
  } catch (const std::exception& error) {
    std::cerr << "nvc: " << error.what() << '\n';
    return 2;
  }
}
