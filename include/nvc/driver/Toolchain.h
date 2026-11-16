#pragma once
#include "nvc/driver/Compiler.h"
#include <filesystem>
namespace nvc::driver {
struct ExecutableOptions {
  std::filesystem::path backend, object_binder, linker, sdk, runtime_interface, output;
  std::optional<std::filesystem::path> save_temps, build_directory, cache_directory, map, trace;
  std::vector<std::filesystem::path> package_objects, native_objects;
  std::string root_package;
  std::vector<std::filesystem::path> protected_inputs;
};
// Explicit tools only. Returns the NVLD machine response; primary publication
// remains the linker's checked atomic transaction. Throws on process/I/O errors.
std::string buildExecutable(const CompilationBatch& compilation, const ExecutableOptions& options);
} // namespace nvc::driver
