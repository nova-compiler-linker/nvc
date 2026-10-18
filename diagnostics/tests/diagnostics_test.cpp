#include "nvc/diagnostics/Diagnostics.h"

#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace nvc::diagnostics;
namespace {
void check(bool value, int line) { if (!value) throw std::runtime_error("check failed at line " + std::to_string(line)); }
#define CHECK(x) check(static_cast<bool>(x), __LINE__)
template<class F> void rejects(F run) {
  bool rejected = false;
  try { run(); } catch (const std::exception&) { rejected = true; }
  CHECK(rejected);
}
Registry registry;
Diagnostic make(std::string text = "bad input") {
  return (DiagnosticBuilder(registry.get(id::external_failure)) << text).build();
}
Catalog load(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  CHECK(input.good()); return Catalog::load(input);
}
void sourcePositions() {
  SourceManager sources;
  auto file = sources.addBuffer("路径/包.nova", "\t中文x\r\n\nlast\n");
  auto p = sources.resolve(sources.location(file, 1, 8));
  CHECK(p.file == "路径/包.nova" && p.line == 1 && p.column == 8);
  CHECK(p.source_line == "\t中文x");
  CHECK(sources.resolve(sources.location(file, 4, 1)).source_line.empty());
  CHECK(sources.resolve(sources.location(file, 2, 1)).has_source);
  CHECK(sources.resolve({}).file.empty());
  CHECK(sources.external("unknown", 4, 0).column == 0);
  CHECK(!sources.external("unknown", 0, 0).has_source);
  rejects([&] { sources.addBuffer("路径/包.nova", "changed"); });
  rejects([&] { sources.resolve({file, 100}); });
  rejects([&] { sources.location(file, 0, 1); });
  rejects([&] { sources.location(file, 1, 10); });
  rejects([&] { sources.location(file, 2, 2); });
  rejects([&] { sources.resolveRange(SourceRange{{file, 5}, {file, 4}}); });
  auto other = sources.addBuffer("other", "");
  rejects([&] { sources.resolveRange(SourceRange{{file, 0}, {other, 0}}); });
  rejects([&] { sources.external("", 1, 1); });
  rejects([&] { sources.external("file", 0, 1); });
}
void registryAndFormat() {
  Registry definitions;
  definitions.add({"type.convert", Level::Error, "types", "", "%1 to %0 (%%), %1"});
  auto builder = DiagnosticBuilder(definitions.get("type.convert"));
  builder << "int" << "文本%0";
  CHECK(builder.build().message == "文本%0 to int (%), 文本%0");
  CHECK(builder.build().message == builder.build().message);
  rejects([&] { DiagnosticBuilder(definitions.get("type.convert")).build(); });
  rejects([&] { (DiagnosticBuilder(definitions.get(id::external_failure)) << 1 << 2).build(); });
  rejects([&] { definitions.add({"bad", Level::Error, "types", "", "%select"}); });
  rejects([&] { definitions.add({"bad", Level::Error, "types", "", "%999999999999999999999999999999999999999"}); });
  rejects([&] { definitions.add({"type.convert", Level::Error, "types", "", "x"}); });
  rejects([&] { definitions.get("missing"); });
  rejects([&] { definitions.add({"bad\n", Level::Error, "types", "", "x"}); });
  // Registration uses the same macro-table pattern for a consuming team.
#define NVC_DIAGNOSTIC(symbol, level, category, group, format) \
  definitions.add({#symbol, Level::level, category, group, format});
  NVC_DIAGNOSTIC(team_example, Warning, "frontend", "unused", "unused name '%0'")
#undef NVC_DIAGNOSTIC
  CHECK(definitions.get("team_example").group == "unused");
}
void textAndOwnership() {
  Diagnostic diagnostic;
  {
    SourceManager sources;
    auto file = sources.addBuffer("中文.nova", "\t中文x\n");
    auto pos = [&](std::size_t col) { return sources.resolve(sources.location(file, 1, col)); };
    auto builder = DiagnosticBuilder(registry.get(id::external_failure), pos(8));
    builder << "bad input";
    diagnostic = builder.range({pos(2), pos(9)}).note("related", pos(2))
      .fix({{pos(9), pos(9)}, ";"}).context({"pass", "dce", {}}).build();
  }
  std::ostringstream out;
  TextConsumer consumer(out);
  consumer.handle(diagnostic);
  CHECK(out.str() ==
    "中文.nova:1:8: error: bad input [external_failure, external]\n"
    " 1 |         中文x\n"
    "   |         ~~~~^\n"
    "中文.nova:1:2: note: related\n"
    " 1 |         中文x\n"
    "   |         ^\n"
    "中文.nova:1:9: note: fix-it: insert ';'\n"
    " 1 |         中文x\n"
    "   |              ^\n"
    "nvc: note: while processing pass 'dce'\n");
  std::ostringstream colored;
  TextConsumer color(colored, {true, false, 4}); color.handle(make());
  CHECK(colored.str().find("\033[1;31merror:") != std::string::npos);
  rejects([&] { TextConsumer invalid(out, {false, true, 0}); });
  auto dangerous = make("a\n\033[31m");
  dangerous.location.file = "x\n";
  std::ostringstream safe;
  TextConsumer clean(safe); clean.handle(dangerous);
  CHECK(safe.str().find("x\\n: error: a\\n\\x1b[31m") != std::string::npos);
  SourceManager bytes;
  auto file = bytes.addBuffer("bytes", std::string("\xff", 1) + "x");
  auto d = make(); d.location = bytes.resolve({file, 1});
  std::ostringstream invalid_utf8; TextConsumer invalid_consumer(invalid_utf8); invalid_consumer.handle(d);
  CHECK(invalid_utf8.str().find("\\xffx\n   |     ^") != std::string::npos);
}
void policies() {
  CollectingConsumer collector;
  Engine engine(collector, {false, 2, {}});
  engine.emit(make()); engine.emit(make()); CHECK(engine.errorCount() == 2 && !engine.stopped());
  engine.emit(make()); engine.emit(make());
  CHECK(collector.diagnostics.size() == 3 && engine.errorCount() == 3 && engine.stopped());
  CHECK(collector.diagnostics.back().id == id::error_limit);
  Definition warning{"warn", Level::Warning, "types", "conversion", "warning"};
  Diagnostic d = DiagnosticBuilder(warning).build();
  CollectingConsumer ignored;
  Engine ignore(ignored, {true, 0, {{"conversion", Level::Ignored}}}); ignore.emit(d);
  CHECK(ignored.diagnostics.empty() && ignore.errorCount() == 0);
  Engine promote(ignored, {true, 0, {}}); promote.emit(d);
  CHECK(promote.errorCount() == 1 && ignored.diagnostics.back().level == Level::Error);
  Engine exception(ignored, {true, 0, {{"conversion", Level::Warning}}}); exception.emit(d);
  CHECK(exception.warningCount() == 1 && exception.errorCount() == 0);
  d.level = Level::Error; ignore.emit(d); CHECK(ignore.errorCount() == 1);
  d.level = Level::Fatal; exception.emit(d); exception.emit(make()); CHECK(exception.stopped() && exception.errorCount() == 1);
  rejects([&] { Engine invalid(ignored, {false, 0, {{"x", Level::Note}}}); });
}
void propagation() {
  int executed = 0;
  PipelineBuilder inner(registry);
  inner.addStage("lowering", [&]() -> Result<void> { ++executed; return Failure(make()); });
  inner.addStage("never", [&]() -> Result<void> { ++executed; return {}; });
  PipelineBuilder outer(registry);
  outer.addStage("compile", [&] { return inner.run(); });
  auto result = outer.run(); CHECK(!result && executed == 1);
  CHECK(result.error().diagnostics[0].context.size() == 2);
  CHECK(result.error().diagnostics[0].context[0].name == "compile");
  CollectingConsumer collector; Engine engine(collector); engine.emit(result.error());
  CHECK(collector.diagnostics.size() == 1);
  PipelineBuilder legacy(registry);
  legacy.addLegacyStage("old-pass", [] { throw std::invalid_argument("bad operands"); });
  auto failed = legacy.run(); CHECK(!failed && failed.error().diagnostics[0].id == id::unhandled_exception);
  CHECK(failed.error().diagnostics[0].context[0].name == "old-pass");
  PipelineBuilder memory(registry); memory.addLegacyStage("oom", [] { throw std::bad_alloc(); });
  bool oom = false; try { (void)memory.run(); } catch (const std::bad_alloc&) { oom = true; } CHECK(oom);
  Result<std::unique_ptr<int>> move_only(std::make_unique<int>(4));
  CHECK(*move_only.value() == 4);
  Result<int> value(12); CHECK(value && value.value() == 12);
  Result<int> error{Failure(make())}; CHECK(!error && error.error().diagnostics.size() == 1);
  Result<void> success; rejects([&] { success.error(); });
  rejects([&] { Failure empty(std::vector<Diagnostic>{}); });
  rejects([&] { outer.addStage("", [] { return Result<void>{}; }); });
  rejects([&] { outer.addLegacyStage("bad", {}); });
}
void localization(const std::string& path) {
  Catalog en = load(path + "/en-US.lang"), zh = load(path + "/zh-CN.lang");
  Definition definition{"demo.type_mismatch", Level::Error, "types", "", "cannot convert '%0' to '%1'"};
  auto d = (DiagnosticBuilder(definition) << "包.类型" << "int").build();
  d.context.push_back({"pass", "dce", {}});
  auto note = DiagnosticBuilder({"demo.previous", Level::Note, "types", "", "previous declaration is here"}).build();
  DiagnosticBuilder b(definition); b << "包.类型" << "int";
  d = b.note(note).context({"pass", "dce", {}}).build();
  CHECK(zh.render(d) == "无法将“包.类型”转换为“int”");
  CHECK(en.render(d) == d.message);
  std::ostringstream out; TextConsumer text(out, {}, zh); text.handle(d);
  CHECK(out.str().find("错误: 无法将") != std::string::npos);
  CHECK(out.str().find("说明: 先前的声明位于此处") != std::string::npos);
  CHECK(out.str().find("处理优化步骤“dce”时") != std::string::npos);
  Catalog custom; custom.add("demo.type_mismatch", "%1 ← %0 (%0)");
  CHECK(custom.render(d) == "int ← 包.类型 (包.类型)");
  Catalog bad; bad.add("demo.type_mismatch", "%0 only"); rejects([&] { bad.render(d); });
  CHECK(zh.format("unknown", "fallback %0", {"包"}) == "fallback 包");
  CHECK(zh.render(make("external 100%0")) == "external 100%0");
  std::istringstream encoded("\xef\xbb\xbf# comment\r\ncustom.key=中文\\n下一行=值\\\\\r\n");
  auto pack = Catalog::load(encoded);
  CHECK(pack.format("custom.key", "") == "中文\n下一行=值\\");
  rejects([&] { std::istringstream input("x=1\nx=2\n"); Catalog::load(input); });
  rejects([&] { std::istringstream input("bad line\n"); Catalog::load(input); });
  rejects([&] { std::istringstream input("x=\\q\n"); Catalog::load(input); });
  rejects([&] { Catalog c; c.add("x", std::string("\xff", 1)); });
  rejects([&] { Catalog c; c.add("x", "%"); });
  // Every shipped key must have a placeholder-compatible English counterpart.
  std::ifstream english(path + "/en-US.lang"); std::string line;
  while (std::getline(english, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto equal = line.find('='); auto key = line.substr(0, equal); auto fallback = line.substr(equal+1);
    std::vector<std::string> args;
    if (fallback.find("%0") != std::string::npos) args.push_back("甲");
    if (fallback.find("%1") != std::string::npos) args.push_back("乙");
    CHECK(!zh.format(key, fallback, args).empty());
  }
}
void json() {
  auto d = make("quoted \"text\"\n\\");
  std::ostringstream output; JsonConsumer consumer(output); consumer.handle(d);
  CHECK(output.str() == "{\"id\":\"external_failure\",\"level\":\"error\",\"category\":\"external\",\"group\":\"\",\"message\":\"quoted \\\"text\\\"\\n\\\\\",\"location\":null,\"ranges\":[],\"fixits\":[],\"notes\":[],\"context\":[]}\n");
  auto invalid = make(std::string("\xff", 1));
  std::ostringstream invalid_output; JsonConsumer invalid_consumer(invalid_output); invalid_consumer.handle(invalid);
  CHECK(invalid_output.str().find("\\u00ff") != std::string::npos);

  SourceManager sources; auto file = sources.addBuffer("file", "abcd");
  auto begin = sources.resolve({file, 0}), end = sources.resolve({file, 3});
  DiagnosticBuilder b(registry.get(id::external_failure), begin); b << "bad";
  auto detailed = b.range({begin, end}).fix({{begin, end}, "中文"}).note("note", end).context({"stage", "codegen", {}}).build();
  std::ostringstream all; JsonConsumer full(all); full.handle(detailed);
  CHECK(all.str().find("\"replacement\":\"中文\"") != std::string::npos);
  CHECK(all.str().find("\"name\":\"codegen\"") != std::string::npos);
  rejects([&] { DiagnosticBuilder(registry.get(id::external_failure)).range({end, begin}); });
}
}
int main(int argc, char** argv) {
  try {
    CHECK(argc == 2);
    sourcePositions(); registryAndFormat(); textAndOwnership(); policies(); propagation(); localization(argv[1]); json();
    std::cout << "7 diagnostics groups passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
