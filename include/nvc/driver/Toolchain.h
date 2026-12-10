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
  int optimization = 2;
};
struct ObjectOptions {
  std::filesystem::path backend, output;
  int optimization = 0;
};
// Native source -> object endpoint. The backend is invoked directly; no
// Python bridge, manifest file, binder or linker is involved.
std::string buildObject(const Compilation& compilation, const ObjectOptions& options);
// Explicit tools only. Returns the NVLD machine response; primary publication
// remains the linker's checked atomic transaction. Throws on process/I/O errors.
std::string buildExecutable(const CompilationBatch& compilation, const ExecutableOptions& options);
} // namespace nvc::driver
