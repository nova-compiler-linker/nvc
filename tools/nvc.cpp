#include "nvc/driver/Compiler.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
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
      else if (option == "--primary-module") primaryModule = value();
      else if (option == "-o" || option == "--output") output = value();
      else if (option == "--pass") passes.push_back(value());
      else if (option == "--entrypoint") lowering.emit_entrypoint = true;
      else if (option == "--help" || option == "-h") {
        std::cout << "usage: nvc --target x86_64-unknown-linux-gnu [--entrypoint] [-o FILE.ll] [--manifest FILE.json] [--primary-module NAME] [--abi-declarations FILE.json --abi-package-origin ORIGIN --abi-package-version VERSION] [--pass NAME] [--package NAME] FILE.nova...\n";
        return 0;
      } else if (!option.empty() && option[0] == '-') throw std::invalid_argument("unknown option: " + option);
      else frontend.inputFiles.push_back(option);
    }
    if (frontend.inputFiles.empty() || lowering.target.triple.empty())
      throw std::invalid_argument("source files and an explicit --target are required; see --help");
    if (!output.empty() && manifest.empty()) manifest = output + ".json";
    if(!abiRecord.empty()) {
      if(abiOrigin.empty()||abiVersion.empty())throw std::invalid_argument("ABI declarations require explicit package origin and version");
      lowering.abi_record=nvc::lowering::AbiRecordOptions{abiOrigin,abiVersion};
    } else if(!abiOrigin.empty()||!abiVersion.empty())throw std::invalid_argument("ABI identity options require --abi-declarations");
    // All requested products are distinct from source identities, including hard links.
    auto aliases=[](const std::string& a,const std::string& b) {
      if(std::filesystem::weakly_canonical(a)==std::filesystem::weakly_canonical(b))return true;
      std::error_code error;return std::filesystem::equivalent(a,b,error)&&!error;
    };
    std::vector<std::string> outputs;
    for(const auto& file:{output,manifest,abiRecord})if(!file.empty())outputs.push_back(file);
    for(std::size_t i=0;i<outputs.size();++i) {
      for(const auto& source:frontend.inputFiles)if(aliases(outputs[i],source))throw std::invalid_argument("output aliases a source file");
      for(std::size_t j=0;j<i;++j)if(aliases(outputs[i],outputs[j]))throw std::invalid_argument("output artifacts must be distinct");
    }
    auto result = nvc::driver::compile(frontend, lowering, passes, primaryModule);
    if (!result) {
      nvc::diagnostics::TextConsumer printer(std::cerr);
      nvc::diagnostics::Engine engine(printer);
      engine.emit(result.error());
      return 1;
    }
    for (const auto& diagnostic : result.value().frontend_diagnostics) std::cerr << diagnostic << '\n';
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
