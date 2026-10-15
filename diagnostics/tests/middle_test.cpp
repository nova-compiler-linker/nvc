#include "nvc/diagnostics/MiddleEnd.h"

#include <iostream>
#include <stdexcept>

using namespace nvc::diagnostics;
void check(bool value, int line) { if (!value) throw std::runtime_error("check failed at line " + std::to_string(line)); }
#define CHECK(x) check(static_cast<bool>(x), __LINE__)
int main() {
  try {
    Registry registry; SourceManager sources;
    auto file = sources.addBuffer("包.nova", "return value\n");
    (void)file;
    std::vector<Diagnostic> owned;
    {
      nvc::ir::Context context;
      nvc::ir::Module module(context, "module", {"x86_64-unknown-unknown", ""});
      auto& function = module.addFunction("函数", context.intType(32), {});
      auto& block = function.addBlock();
      nvc::ir::Builder builder(block);
      auto& ret = builder.ret(context.integer(context.intType(32), 1));
      ret.setSourceLocation({"包.nova", 1, 1});
      ret.setOperand(0, context.integer(context.intType(8), 1));
      auto failed = verifyModule(module, registry, sources);
      CHECK(!failed);
      owned = failed.error().diagnostics;
      CHECK(owned.front().location.file == "包.nova" && owned.front().location.has_source);
      CHECK(owned.front().context.size() == 3);
      PipelineBuilder pipeline(registry); addMiddlePass(pipeline, module, "dce", registry, sources);
      auto result = pipeline.run(); CHECK(!result);
      CHECK(result.error().diagnostics.front().context.front().name == "dce");
      ret.setSourceLocation({"包.nova", 99, 1});
      auto stale = verifyModule(module, registry, sources);
      CHECK(!stale && !stale.error().diagnostics.front().location.has_source);
      CHECK(stale.error().diagnostics.front().notes.size() == 1);
      ret.setOperand(0, context.integer(context.intType(32), 1));
      CHECK(verifyModule(module, registry, sources));
      CHECK(pipeline.run());
      PipelineBuilder invalid(registry); addMiddlePass(invalid, module, "internalize", registry, sources);
      auto missing_exports = invalid.run(); CHECK(!missing_exports);
      CHECK(missing_exports.error().diagnostics.front().id == id::unhandled_exception);
      PipelineBuilder exported(registry); addMiddlePass(exported, module, "internalize", registry, sources, std::vector<std::string>{"函数"});
      CHECK(exported.run());
      auto& no_entry = module.addFunction("empty", context.voidType(), {}); (void)no_entry;
      auto multi = verifyModule(module, registry, sources); CHECK(!multi);
      CHECK(multi.error().diagnostics.front().location.file.empty());
    }
    std::ostringstream out; TextConsumer consumer(out); consumer.handle(owned.front());
    CHECK(out.str().find("函数") != std::string::npos);
    std::cout << "middle-end diagnostic adapter passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
