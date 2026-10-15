// Nova LLVM backend: validated, lowered LLVM IR -> x86-64 Linux object/assembly.
// Nova language semantics are the responsibility of the front/middle-end.
#include "llvm/TargetParser/Triple.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/IR/LegacyPassManager.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace {
constexpr std::string_view kTarget = "x86_64-unknown-linux-gnu";

struct Options {
  std::string input;
  std::string output;
  std::string triple = std::string(kTarget);
  std::string cpu = "generic";
  std::string features;
  llvm::CodeGenFileType file_type = llvm::CodeGenFileType::ObjectFile;
  llvm::CodeGenOptLevel opt_level = llvm::CodeGenOptLevel::None;
};

void usage(llvm::raw_ostream &out) {
  out << "Nova LLVM backend (x86-64 Linux, LLVM " << LLVM_VERSION_STRING << ")\n"
      << "Usage: nova-llvm-backend -i input.ll|input.bc -o output.o|output.s\n"
      << "  --emit obj|asm     Output ELF relocatable object or assembly (default: obj)\n"
      << "  --target TRIPLE    Target triple (default: x86_64-unknown-linux-gnu)\n"
      << "  --cpu NAME         CPU for LLVM target machine (default: generic)\n"
      << "  --features LIST    LLVM target feature string (default: empty)\n"
      << "  --opt 0|1|2|3      LLVM codegen optimization level (default: 0)\n"
      << "  -h, --help         Show this help\n";
}

bool read_value(int &index, int argc, char **argv, std::string &value) {
  if (index + 1 >= argc) {
    llvm::errs() << "error: missing value after " << argv[index] << "\n";
    return false;
  }
  value = argv[++index];
  return true;
}

bool parse_args(int argc, char **argv, Options &opts, bool &show_help) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--help" || arg == "-h") {
      show_help = true;
      return true;
    }
    if (arg == "-i" || arg == "--input") {
      if (!read_value(i, argc, argv, opts.input)) return false;
    } else if (arg == "-o" || arg == "--output") {
      if (!read_value(i, argc, argv, opts.output)) return false;
    } else if (arg == "--target") {
      if (!read_value(i, argc, argv, opts.triple)) return false;
    } else if (arg == "--cpu") {
      if (!read_value(i, argc, argv, opts.cpu)) return false;
    } else if (arg == "--features") {
      if (!read_value(i, argc, argv, opts.features)) return false;
    } else if (arg == "--emit") {
      std::string value;
      if (!read_value(i, argc, argv, value)) return false;
      if (value == "obj") opts.file_type = llvm::CodeGenFileType::ObjectFile;
      else if (value == "asm") opts.file_type = llvm::CodeGenFileType::AssemblyFile;
      else {
        llvm::errs() << "error: unsupported --emit value: " << value << "\n";
        return false;
      }
    } else if (arg == "--opt") {
      std::string value;
      if (!read_value(i, argc, argv, value)) return false;
      if (value == "0") opts.opt_level = llvm::CodeGenOptLevel::None;
      else if (value == "1") opts.opt_level = llvm::CodeGenOptLevel::Less;
      else if (value == "2") opts.opt_level = llvm::CodeGenOptLevel::Default;
      else if (value == "3") opts.opt_level = llvm::CodeGenOptLevel::Aggressive;
      else {
        llvm::errs() << "error: --opt must be 0, 1, 2, or 3\n";
        return false;
      }
    } else {
      llvm::errs() << "error: unknown argument: " << arg << "\n";
      return false;
    }
  }
  if (opts.input.empty() || opts.output.empty() || opts.input == opts.output) {
    llvm::errs() << "error: distinct -i INPUT and -o OUTPUT paths are required\n";
    return false;
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  Options opts;
  bool show_help = false;
  if (!parse_args(argc, argv, opts, show_help)) {
    usage(llvm::errs());
    return 2;
  }
  if (show_help) {
    usage(llvm::outs());
    return 0;
  }

  llvm::Triple triple(opts.triple);
  if (triple.getArch() != llvm::Triple::x86_64 || !triple.isOSLinux() ||
      triple.getEnvironment() != llvm::Triple::GNU) {
    llvm::errs() << "error: only x86-64 Linux GNU target is supported: "
                 << opts.triple << "\n";
    return 2;
  }

  // The current backend intentionally ships only the host x86-64 target.
  if (llvm::InitializeNativeTarget() ||
      llvm::InitializeNativeTargetAsmPrinter()) {
    llvm::errs() << "error: failed to initialize native LLVM target\n";
    return 1;
  }

  llvm::LLVMContext context;
  llvm::SMDiagnostic diagnostic;
  std::unique_ptr<llvm::Module> module =
      llvm::parseIRFile(opts.input, diagnostic, context);
  if (!module) {
    diagnostic.print("nova-llvm-backend", llvm::errs());
    return 1;
  }
  if (llvm::verifyModule(*module, &llvm::errs())) {
    llvm::errs() << "error: input LLVM module failed verification\n";
    return 1;
  }

  if (!module->getTargetTriple().empty() &&
      llvm::Triple::normalize(module->getTargetTriple()) !=
          llvm::Triple::normalize(opts.triple)) {
    llvm::errs() << "error: input target triple '" << module->getTargetTriple()
                 << "' differs from selected target '" << opts.triple << "'\n";
    return 1;
  }

  std::string error;
  const llvm::Target *target = llvm::TargetRegistry::lookupTarget(opts.triple, error);
  if (!target) {
    llvm::errs() << "error: LLVM target lookup failed: " << error << "\n";
    return 1;
  }

  llvm::TargetOptions target_options;
  std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(
      opts.triple, opts.cpu, opts.features, target_options,
      std::optional<llvm::Reloc::Model>(llvm::Reloc::Static),
      std::optional<llvm::CodeModel::Model>(llvm::CodeModel::Small),
      opts.opt_level));
  if (!machine) {
    llvm::errs() << "error: target machine creation failed\n";
    return 1;
  }

  const std::string machine_layout = machine->createDataLayout().getStringRepresentation();
  if (!module->getDataLayoutStr().empty() &&
      module->getDataLayoutStr() != machine_layout) {
    llvm::errs() << "error: LLVM module DataLayout disagrees with target machine\n"
                 << "  module:  " << module->getDataLayoutStr() << "\n"
                 << "  backend: " << machine_layout << "\n";
    return 1;
  }
  module->setTargetTriple(opts.triple);
  module->setDataLayout(machine->createDataLayout());

  std::error_code ec;
  llvm::raw_fd_ostream output(opts.output, ec, llvm::sys::fs::OF_None);
  if (ec) {
    llvm::errs() << "error: cannot write '" << opts.output << "': " << ec.message() << "\n";
    return 1;
  }
  {
    // LLVM's asm printer may finalize its stream in pass destruction.
    // Keep output alive until all emission passes are destroyed.
    llvm::legacy::PassManager passes;
    if (machine->addPassesToEmitFile(passes, output, nullptr, opts.file_type)) {
      llvm::errs() << "error: LLVM target cannot emit requested output format\n";
      output.close();
      llvm::sys::fs::remove(opts.output);
      return 1;
    }
    passes.run(*module);
  }
  output.flush();
  if (output.has_error()) {
    llvm::errs() << "error: writing output failed\n";
    output.close();
    llvm::sys::fs::remove(opts.output);
    return 1;
  }
  output.close();
  return 0;
}
