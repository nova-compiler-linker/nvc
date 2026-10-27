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
    std::string output, manifest;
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
      else if (option == "-o" || option == "--output") output = value();
      else if (option == "--pass") passes.push_back(value());
      else if (option == "--entrypoint") lowering.emit_entrypoint = true;
      else if (option == "--help" || option == "-h") {
        std::cout << "usage: nvc --target x86_64-unknown-linux-gnu [--entrypoint] [-o FILE.ll] [--manifest FILE.json] [--pass NAME] [--package NAME] FILE.nova...\n";
        return 0;
      } else if (!option.empty() && option[0] == '-') throw std::invalid_argument("unknown option: " + option);
      else frontend.inputFiles.push_back(option);
    }
    if (frontend.inputFiles.empty() || lowering.target.triple.empty())
      throw std::invalid_argument("source files and an explicit --target are required; see --help");
    if (!output.empty() && manifest.empty()) manifest = output + ".json";
    // Reject aliases before opening any output, including symlinks to inputs.
    auto path = [](const std::string& p) { return std::filesystem::weakly_canonical(p); };
    for (const auto& input : frontend.inputFiles)
      if ((!output.empty() && path(input) == path(output)) || (!manifest.empty() && path(input) == path(manifest)))
        throw std::invalid_argument("outputs must not overwrite source files");
    if (!output.empty() && !manifest.empty() && path(output) == path(manifest))
      throw std::invalid_argument("IR and manifest outputs must be distinct");
    auto result = nvc::driver::compile(frontend, lowering, passes);
    if (!result) {
      nvc::diagnostics::TextConsumer printer(std::cerr);
      nvc::diagnostics::Engine engine(printer);
      engine.emit(result.error());
      return 1;
    }
    for (const auto& diagnostic : result.value().frontend_diagnostics) std::cerr << diagnostic << '\n';
    if (!manifest.empty()) write(manifest, result.value().artifact.manifest);
    if (!output.empty()) write(output, result.value().artifact.llvm_ir);
    else std::cout << result.value().artifact.llvm_ir;
    return std::cout ? 0 : 2;
  } catch (const std::exception& error) {
    std::cerr << "nvc: " << error.what() << '\n';
    return 2;
  }
}
