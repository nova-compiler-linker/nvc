// CLI entry point; LLVM TargetMachine emission lives in nova_backend_codegen.
#include "nova/backend/CodeGen.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <string_view>
#include <utility>

#ifndef NOVA_BACKEND_VERSION
#define NOVA_BACKEND_VERSION "dev"
#endif

namespace {
struct Arguments {
  std::string input;
  std::string output;
  nova::backend::CodeGenOptions codegen;
};

void usage(llvm::raw_ostream &out) {
  out << "Nova LLVM backend (x86-64 Linux, LLVM " << LLVM_VERSION_STRING << ")\n"
      << "Usage: nova-llvm-backend -i input.ll|input.bc -o output.o|output.s\n"
      << "  --emit obj|asm     Output ELF relocatable object or assembly (default: obj)\n"
      << "  --target TRIPLE    Target triple (default: x86_64-unknown-linux-gnu)\n"
      << "  --cpu NAME         CPU for LLVM target machine (default: generic)\n"
      << "  --features LIST    LLVM target feature string (default: empty)\n"
      << "  --opt 0|1|2|3      LLVM codegen optimization level (default: 0)\n"
      << "  --reloc-model static|pic  Relocation model (default: static)\n"
      << "  -h, --help         Show this help\n";
}

bool readValue(int &index, int argc, char **argv, std::string &value) {
  if (index + 1 == argc) {
    llvm::errs() << "error: missing value after " << argv[index] << "\n";
    return false;
  }
  value = argv[++index];
  return true;
}

bool parseArgs(int argc, char **argv, Arguments &args, bool &help) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "-h" || arg == "--help") {
      help = true;
      return true;
    }
    if (arg == "-i" || arg == "--input") {
      if (!readValue(i, argc, argv, args.input)) return false;
    } else if (arg == "-o" || arg == "--output") {
      if (!readValue(i, argc, argv, args.output)) return false;
    } else if (arg == "--target") {
      if (!readValue(i, argc, argv, args.codegen.triple)) return false;
    } else if (arg == "--cpu") {
      if (!readValue(i, argc, argv, args.codegen.cpu)) return false;
    } else if (arg == "--features") {
      if (!readValue(i, argc, argv, args.codegen.features)) return false;
    } else if (arg == "--emit") {
      std::string value;
      if (!readValue(i, argc, argv, value)) return false;
      if (value == "obj") args.codegen.output_kind = nova::backend::OutputKind::Object;
      else if (value == "asm") args.codegen.output_kind = nova::backend::OutputKind::Assembly;
      else {
        llvm::errs() << "error: unsupported --emit value: " << value << "\n";
        return false;
      }
    } else if (arg == "--opt") {
      std::string value;
      if (!readValue(i, argc, argv, value)) return false;
      if (value == "0") args.codegen.opt_level = llvm::CodeGenOptLevel::None;
      else if (value == "1") args.codegen.opt_level = llvm::CodeGenOptLevel::Less;
      else if (value == "2") args.codegen.opt_level = llvm::CodeGenOptLevel::Default;
      else if (value == "3") args.codegen.opt_level = llvm::CodeGenOptLevel::Aggressive;
      else {
        llvm::errs() << "error: --opt must be 0, 1, 2, or 3\n";
        return false;
      }
    } else if (arg == "--reloc-model") {
      std::string value;
      if (!readValue(i, argc, argv, value)) return false;
      if (value == "static") args.codegen.reloc_model = nova::backend::RelocModel::Static;
      else if (value == "pic") args.codegen.reloc_model = nova::backend::RelocModel::PIC;
      else {
        llvm::errs() << "error: --reloc-model must be static or pic\n";
        return false;
      }
    } else {
      llvm::errs() << "error: unknown argument: " << arg << "\n";
      return false;
    }
  }
  if (args.input.empty() || args.output.empty() || args.input == args.output) {
    llvm::errs() << "error: distinct -i INPUT and -o OUTPUT paths are required\n";
    return false;
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--version") {
    llvm::outs() << "nova-llvm-backend " << NOVA_BACKEND_VERSION
                 << " (LLVM " << LLVM_VERSION_STRING << ")\n";
    return 0;
  }
  Arguments args;
  bool help = false;
  if (!parseArgs(argc, argv, args, help)) {
    usage(llvm::errs());
    return 2;
  }
  if (help) {
    usage(llvm::outs());
    return 0;
  }
  if (llvm::Error error =
          nova::backend::compileIRFile(args.input, args.output, args.codegen)) {
    llvm::errs() << "error: " << llvm::toString(std::move(error)) << "\n";
    return 1;
  }
  return 0;
}
