#include "nova/backend/CodeGen.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Triple.h"

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

namespace nova::backend {
namespace {

llvm::Error fail(const llvm::Twine &message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), message);
}

llvm::Error checkModule(llvm::Module &module, const CodeGenOptions &options,
                        llvm::TargetMachine &machine) {
  std::string diagnostics;
  llvm::raw_string_ostream diag_stream(diagnostics);
  if (llvm::verifyModule(module, &diag_stream))
    return fail("input LLVM module failed verification:\n" + diag_stream.str());

  if (!module.getTargetTriple().empty() &&
      llvm::Triple::normalize(module.getTargetTriple()) !=
          llvm::Triple::normalize(options.triple))
    return fail("input target triple '" + module.getTargetTriple() +
                "' differs from selected target '" + options.triple + "'");

  const std::string layout = machine.createDataLayout().getStringRepresentation();
  if (!module.getDataLayoutStr().empty() && module.getDataLayoutStr() != layout)
    return fail("LLVM module DataLayout disagrees with target machine\n  module:  " +
                module.getDataLayoutStr() + "\n  backend: " + layout);

  module.setTargetTriple(options.triple);
  module.setDataLayout(machine.createDataLayout());
  return llvm::Error::success();
}

llvm::Expected<std::unique_ptr<llvm::TargetMachine>>
createMachine(const CodeGenOptions &options) {
  llvm::Triple triple(options.triple);
  if (triple.getArch() != llvm::Triple::x86_64 || !triple.isOSLinux() ||
      triple.getEnvironment() != llvm::Triple::GNU)
    return fail("only x86-64 Linux GNU target is supported: " + options.triple);

  // The selected delivery target is X86, independent of the build host.
  // Initialization is process-global; a local static performs it exactly once.
  static const bool initialized = [] {
    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();
    return true;
  }();
  (void)initialized;

  std::string diagnostic;
  const llvm::Target *target =
      llvm::TargetRegistry::lookupTarget(options.triple, diagnostic);
  if (!target)
    return fail("LLVM target lookup failed: " + diagnostic);

  llvm::TargetOptions target_options;
  std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(
      options.triple, options.cpu, options.features, target_options,
      options.reloc_model == RelocModel::PIC ? llvm::Reloc::PIC_ : llvm::Reloc::Static,
      llvm::CodeModel::Small, options.opt_level));
  if (!machine)
    return fail("target machine creation failed");
  return std::move(machine);
}
} // namespace

llvm::Error emitModule(llvm::Module &module, llvm::raw_pwrite_stream &output,
                       const CodeGenOptions &options) {
  auto maybe_machine = createMachine(options);
  if (!maybe_machine)
    return maybe_machine.takeError();
  auto &machine = **maybe_machine;

  if (llvm::Error error = checkModule(module, options, machine))
    return error;

  {
    // LLVM's asm printer may finalize its stream in pass destruction.
    llvm::legacy::PassManager passes;
    const auto kind = options.output_kind == OutputKind::Object
                          ? llvm::CodeGenFileType::ObjectFile
                          : llvm::CodeGenFileType::AssemblyFile;
    if (machine.addPassesToEmitFile(passes, output, nullptr, kind))
      return fail("LLVM target cannot emit requested output format");
    passes.run(module);
  }
  // Generic raw_pwrite_stream has no has_error(); the concrete file sink
  // performs I/O checks after the emission passes finish.
  output.flush();
  return llvm::Error::success();
}

llvm::Error emitModuleToFile(llvm::Module &module, llvm::StringRef output_path,
                             const CodeGenOptions &options) {
  if (output_path.empty())
    return fail("output path cannot be empty");

  llvm::SmallString<256> temporary;
  int fd = -1;
  std::error_code ec = llvm::sys::fs::createUniqueFile(
      output_path.str() + ".tmp-%%%%%%", fd, temporary);
  if (ec)
    return fail("cannot create output temporary file: " + ec.message());
  auto cleanup = llvm::make_scope_exit([&] { llvm::sys::fs::remove(temporary); });

  {
    llvm::raw_fd_ostream output(fd, /*shouldClose=*/true);
    if (llvm::Error error = emitModule(module, output, options))
      return error;
    output.flush();
    if (output.has_error())
      return fail("writing output temporary file failed");
    output.close();
    if (output.has_error())
      return fail("closing output temporary file failed");
  }
  ec = llvm::sys::fs::rename(temporary, output_path);
  if (ec)
    return fail("cannot install output file: " + ec.message());
  return llvm::Error::success();
}

llvm::Error compileIRFile(llvm::StringRef input_path, llvm::StringRef output_path,
                          const CodeGenOptions &options) {
  if (input_path.empty() || output_path.empty())
    return fail("distinct -i INPUT and -o OUTPUT paths are required");
  if (input_path == output_path)
    return fail("input and output refer to the same file");
  std::error_code ec;
  if (std::filesystem::equivalent(input_path.str(), output_path.str(), ec) && !ec)
    return fail("input and output refer to the same file");

  llvm::LLVMContext context;
  llvm::SMDiagnostic diagnostic;
  std::unique_ptr<llvm::Module> module =
      llvm::parseIRFile(input_path, diagnostic, context);
  if (!module) {
    std::string reason;
    llvm::raw_string_ostream stream(reason);
    diagnostic.print("nova-llvm-backend", stream);
    return fail(stream.str());
  }
  return emitModuleToFile(*module, output_path, options);
}
} // namespace nova::backend
