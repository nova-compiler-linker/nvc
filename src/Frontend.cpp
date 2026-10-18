#include "nova/Frontend.h"

#include <fstream>
#include <filesystem>
#include <sstream>

#include "nova/Lower/Emitter.h"
#include "nova/Parse/Parser.h"
#include "nova/Sema/Sema.h"

namespace nova {

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

std::string moduleDisplayName(const std::string& path) {
  // Module name = basename without ".nova" (§11.1 [1]). Display path keeps the
  // original string for diagnostics.
  std::string base = path;
  std::size_t slash = base.find_last_of("/\\");
  if (slash != std::string::npos) base = base.substr(slash + 1);
  if (base.size() > 5 && base.substr(base.size() - 5) == ".nova") {
    base = base.substr(0, base.size() - 5);
  }
  return base;
}

struct ParsedModule {
  ModuleInfo* module;
  std::unique_ptr<ParseOutput> output;
};

void renderDiagnostics(const DiagnosticEngine& diags, FrontendResult& result) {
  result.diagnostics = diags.diagnostics();
  result.renderedDiagnostics.clear();
  result.renderedDiagnostics.reserve(result.diagnostics.size());
  for (const Diagnostic& diagnostic : result.diagnostics) {
    result.renderedDiagnostics.push_back(diags.render(diagnostic));
  }
}

FrontendResult runPipeline(AstContext& ctx, SourceManager& sm, DiagnosticEngine& diags,
                           const FrontendOptions& options, std::vector<ParsedModule> parsed,
                           FileIndex uniFile, FileIndex mathFile, FrontendResult& result) {
  // Semantic analysis.
  Sema sema(ctx, sm, diags, options.packageName, uniFile, mathFile);
  std::vector<ModuleInfo*> modules;
  std::vector<ParseOutput*> outputs;
  modules.reserve(parsed.size());
  outputs.reserve(parsed.size());
  for (ParsedModule& p : parsed) {
    modules.push_back(p.module);
    outputs.push_back(p.output.get());
  }
  sema.run(modules, outputs);

  renderDiagnostics(diags, result);

  if (diags.hasErrors()) {
    return result;
  }

  // Contract emission.
  EmitterOptions emitOpts;
  emitOpts.semanticBaseline = options.semanticBaseline;
  ContractEmitter emitter(sm, sema, emitOpts);
  nova::ast::v1::TranslationUnit tu;
  if (!emitter.emit(tu)) {
    renderDiagnostics(diags, result);
    return result;
  }

  result.success = true;
  result.translationUnit = std::move(tu);
  renderDiagnostics(diags, result);
  return result;
}

} // namespace

FrontendResult compileFrontend(const FrontendOptions& options) {
  FrontendResult result;
  SourceManager sm;
  DiagnosticEngine diags(sm);
  AstContext ctx;

  // Register the built-in interface pseudo files first so that synthesized
  // declarations own valid spans (契约 §3.1: 不能用无效文件号代表合成节点).
  FileIndex uniFile = sm.addFile("<builtin:uni>", "");
  FileIndex mathFile = sm.addFile("<builtin:math>", "");

  std::vector<ParsedModule> parsed;
  parsed.reserve(options.inputFiles.size());

  for (const std::string& path : options.inputFiles) {
    std::string content;
    if (!readFile(path, content)) {
      SourceRange none;
      diags.report(Severity::Fatal, diag::ImportResolve,
                   "cannot read input file '" + path + "'", none);
      break;
    }
    FileIndex file = sm.addFile(path, content);
    std::string moduleName = moduleDisplayName(path);
    Parser parser(ctx, sm, file, diags, options.packageName, moduleName);
    auto out = std::make_unique<ParseOutput>(parser.parseModule());
    parsed.push_back({out->module, std::move(out)});
  }
  return runPipeline(ctx, sm, diags, options, std::move(parsed), uniFile, mathFile, result);
}

FrontendResult compileFrontendFromMemory(
    const std::vector<std::pair<std::string, std::string>>& modules,
    const std::string& packageName) {
  FrontendResult result;
  FrontendOptions options;
  options.packageName = packageName;
  SourceManager sm;
  DiagnosticEngine diags(sm);
  AstContext ctx;

  FileIndex uniFile = sm.addFile("<builtin:uni>", "");
  FileIndex mathFile = sm.addFile("<builtin:math>", "");

  std::vector<ParsedModule> parsed;
  parsed.reserve(modules.size());

  for (const auto& [path, content] : modules) {
    FileIndex file = sm.addFile(path, content);
    std::string moduleName = moduleDisplayName(path);
    Parser parser(ctx, sm, file, diags, options.packageName, moduleName);
    auto out = std::make_unique<ParseOutput>(parser.parseModule());
    parsed.push_back({out->module, std::move(out)});
  }
  return runPipeline(ctx, sm, diags, options, std::move(parsed), uniFile, mathFile, result);
}

} // namespace nova
