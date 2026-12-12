// CLI entry point; LLVM TargetMachine emission lives in nova_backend_codegen.
#include "nova/backend/CodeGen.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace {
struct Arguments {
  std::string input;
  std::string output;
  std::string manifest;
  bool target_explicit = false;
  bool require_manifest = false;
  bool native_options = false;
  nova::backend::CodeGenOptions codegen;
};

void usage(llvm::raw_ostream &out) {
  out << "Nova code generation (x86-64 Linux, IR LLVM " << LLVM_VERSION_STRING << ")\n"
      << "Usage: nova-{llvm,native}-backend -i input.ll|input.bc -o output.o|output.s\n"
      << "  --engine llvm|native  Select code generation (default depends on executable)\n"
      << "  --manifest FILE    Validate schema, ABI, target, layout and IR fingerprint\n"
      << "  --require-manifest  Refuse input without an explicit or paired manifest\n"
      << "  --native-trace     Print hotness and allocation decisions to stderr\n"
      << "  --native-loop-weight N / --native-frequency-weight N  Native weights (0..1024)\n"
      << "  --emit obj|asm     Output ELF relocatable object or assembly (default: obj)\n"
      << "  --target TRIPLE    Target triple (default: x86_64-unknown-linux-gnu)\n"
      << "  --cpu NAME         CPU for LLVM target machine (default: generic)\n"
      << "  --features LIST    LLVM target feature string (default: empty)\n"
      << "  --opt 0|1|2|3      Selected engine's codegen optimization level (default: 0)\n"
      << "  --reloc-model static|pic  Relocation model (default: static)\n"
      << "  --fingerprint HEX  Reject the input unless its FNV-1a64 digest matches\n"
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

bool validFingerprint(llvm::StringRef hash) {
  return hash.size() == 16 && std::all_of(hash.begin(),hash.end(),[](unsigned char c){
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

bool readManifest(Arguments &args) {
  constexpr std::uintmax_t maxManifestSize = 16 * 1024 * 1024;
  std::error_code ec;
  const auto size = std::filesystem::file_size(args.manifest, ec);
  if (ec || size > maxManifestSize) {
    llvm::errs() << "error: manifest must be a readable file up to 16 MiB: "
                 << args.manifest << "\n";
    return false;
  }
  auto buffer = llvm::MemoryBuffer::getFile(args.manifest, /*IsText=*/false,
                                            /*RequiresNullTerminator=*/true,
                                            /*IsVolatile=*/true);
  if (!buffer) { llvm::errs() << "error: cannot open manifest " << args.manifest << "\n"; return false; }
  if ((*buffer)->getBufferSize() > maxManifestSize) {
    llvm::errs() << "error: manifest exceeds 16 MiB\n"; return false;
  }
  auto json = llvm::json::parse((*buffer)->getBuffer());
  if (!json) { llvm::errs() << "error: malformed manifest: " << llvm::toString(json.takeError()) << "\n"; return false; }
  const auto *obj = json->getAsObject();
  if (!obj || obj->getInteger("schema") != 1 || obj->getInteger("llvm_ir_version") != 18 ||
      obj->getString("runtime_abi") != "nova-runtime-v1" ||
      obj->getString("target") != "x86_64-unknown-linux-gnu") {
    llvm::errs() << "error: unsupported manifest schema, IR version, Runtime ABI, or target\n";
    return false;
  }
  const auto t = *obj->getString("target");
  const auto hash = obj->getString("ir_fingerprint_fnv1a64");
  const auto layout = obj->getString("data_layout");
  if ((args.target_explicit && args.codegen.triple != t) || !hash || !validFingerprint(*hash) || !layout ||
      (!args.codegen.input_fingerprint.empty() && args.codegen.input_fingerprint != *hash)) {
    llvm::errs() << "error: manifest fingerprint, target or DataLayout conflicts with input options\n"; return false;
  }
  args.codegen.triple = t.str();
  args.codegen.input_fingerprint = hash->str();
  args.codegen.manifest_layout = layout->str();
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
      args.target_explicit = true;
    } else if (arg == "--manifest") {
      if (!readValue(i, argc, argv, args.manifest)) return false;
    } else if (arg == "--require-manifest") {
      args.require_manifest = true;
    } else if (arg == "--engine") {
      std::string value;
      if (!readValue(i, argc, argv, value)) return false;
      if (value == "llvm") args.codegen.engine = nova::backend::Engine::LLVM;
      else if (value == "native") args.codegen.engine = nova::backend::Engine::Native;
      else { llvm::errs() << "error: --engine must be llvm or native\n"; return false; }
    } else if (arg == "--native-trace") {
      args.native_options = args.codegen.native_trace = true;
    } else if (arg == "--native-loop-weight" || arg == "--native-frequency-weight") {
      std::string value;
      unsigned n = 0;
      if (!readValue(i, argc, argv, value)) return false;
      if (llvm::StringRef(value).getAsInteger(10,n) || n > 1024) {
        llvm::errs() << "error: " << arg << " must be in 0..1024\n"; return false;
      }
      args.native_options = true;
      if (arg == "--native-loop-weight") args.codegen.native_loop_weight = n;
      else args.codegen.native_frequency_weight = n;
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
    } else if (arg == "--fingerprint") {
      if (!readValue(i, argc, argv, args.codegen.input_fingerprint)) return false;
      if (!validFingerprint(args.codegen.input_fingerprint)) {
        llvm::errs() << "error: --fingerprint must be a 16-digit hexadecimal FNV-1a64 digest\n";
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
  if (args.native_options && args.codegen.engine != nova::backend::Engine::Native) {
    llvm::errs() << "error: native tuning flags require the native engine\n"; return false;
  }
  if (args.input.empty() || args.output.empty() || args.input == args.output) {
    llvm::errs() << "error: distinct -i INPUT and -o OUTPUT paths are required\n";
    return false;
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  Arguments args;
#ifdef NOVA_DEFAULT_NATIVE
  args.codegen.engine = nova::backend::Engine::Native;
#endif
  bool help = false;
  if (!parseArgs(argc, argv, args, help)) {
    usage(llvm::errs());
    return 2;
  }
  if (help) {
    usage(llvm::outs());
    return 0;
  }
  // Auto-pair the driver's known sibling names; standalone IR without a
  // sibling remains supported, like the existing LLVM CLI.
  if (args.manifest.empty()) {
    auto driverSidecar = std::filesystem::path(args.input);
    driverSidecar.replace_extension(".manifest.json");
    for (const auto &p : {std::filesystem::path(args.input + ".json"),driverSidecar}) {
      std::error_code ec;
      // A dangling sidecar symlink is not equivalent to no handoff.
      // If it was selected, reading it will report a manifest error.
      const auto status = std::filesystem::symlink_status(p, ec);
      if (ec && ec != std::errc::no_such_file_or_directory) {
        llvm::errs() << "error: cannot check manifest: " << ec.message() << "\n";
        return 2;
      }
      if (!std::filesystem::exists(status)) continue;
      if (!args.manifest.empty() && std::filesystem::path(args.manifest) != p) {
        llvm::errs() << "error: ambiguous IR manifests; select one with --manifest\n"; return 2;
      }
      args.manifest = p.string();
    }
  }
  if (args.require_manifest && args.manifest.empty()) {
    llvm::errs() << "error: an IR handoff manifest is required\n";
    return 2;
  }
  if (!args.manifest.empty()) {
    std::error_code ec;
    if (std::filesystem::path(args.manifest) == std::filesystem::path(args.output) ||
        (std::filesystem::equivalent(args.manifest,args.output,ec) && !ec)) {
      llvm::errs() << "error: the output must not overwrite the manifest\n"; return 2;
    }
    if (!readManifest(args)) return 2;
  }
  if (llvm::Error error =
          nova::backend::compileIRFile(args.input, args.output, args.codegen)) {
    llvm::errs() << "error: " << llvm::toString(std::move(error)) << "\n";
    return 1;
  }
  return 0;
}
