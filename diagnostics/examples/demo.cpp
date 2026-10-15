#include "nvc/diagnostics/Diagnostics.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace nvc::diagnostics;
int main(int argc, char** argv) {
  try {
    Catalog catalog;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
      std::string option = argv[i];
      if (option == "--json") json = true;
      else if (option == "--lang" && i+1 < argc) {
        std::ifstream input(argv[++i], std::ios::binary);
        if (!input) throw std::runtime_error("cannot open language pack");
        catalog = Catalog::load(input);
      } else throw std::invalid_argument("usage: nvc-diagnostics-demo [--lang FILE] [--json]");
    }
    Registry registry;
    registry.add({"demo.type_mismatch", Level::Error, "type-check", "", "cannot convert '%0' to '%1'"});
    registry.add({"demo.previous", Level::Note, "type-check", "", "previous declaration is here"});
    SourceManager sources;
    const auto file = sources.addBuffer("示例.nova", "let 数值: int = \"文本\"\n");
    auto at = [&](std::size_t column) { return sources.resolve(sources.location(file, 1, column)); };
    TextConsumer text(std::cerr, {}, catalog);
    JsonConsumer structured(std::cout, catalog);
    Engine engine(json ? static_cast<Consumer&>(structured) : static_cast<Consumer&>(text));
    PipelineBuilder pipeline(registry);
    pipeline.addStage("type-check", [&]() -> Result<void> {
      DiagnosticBuilder builder(registry.get("demo.type_mismatch"), at(19));
      builder << "string" << "int";
      builder.range({at(19), at(27)})
             .note(DiagnosticBuilder(registry.get("demo.previous"), at(5)).build())
             .fix({{at(12), at(15)}, "string"})
             .context({"function", "主函数", {}});
      return Failure(builder.build());
    });
    auto result = pipeline.run();
    if (!result) engine.emit(result.error());
    // Deliberately demonstrates a rejected input. No Nova parser is involved.
    return engine.hasError() ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "nvc-diagnostics-demo: " << error.what() << '\n'; return 2;
  }
}
