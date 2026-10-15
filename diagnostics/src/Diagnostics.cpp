#include "nvc/diagnostics/Diagnostics.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <set>

namespace nvc::diagnostics {
namespace {
struct Token { bool argument; std::size_t index; std::string text; };
std::vector<Token> parse(std::string_view format) {
  std::vector<Token> tokens;
  std::string literal;
  for (std::size_t i = 0; i < format.size();) {
    if (format[i] != '%') { literal += format[i++]; continue; }
    ++i;
    if (i < format.size() && format[i] == '%') { literal += '%'; ++i; continue; }
    if (i == format.size() || format[i] < '0' || format[i] > '9')
      throw std::invalid_argument("diagnostic format expects %% or %<argument index>");
    tokens.push_back({false, 0, std::move(literal)});
    literal.clear();
    std::size_t index = 0;
    while (i < format.size() && format[i] >= '0' && format[i] <= '9') {
      unsigned digit = static_cast<unsigned>(format[i++] - '0');
      if (index > (std::numeric_limits<std::size_t>::max() - digit) / 10)
        throw std::invalid_argument("diagnostic argument index overflow");
      index = index * 10 + digit;
    }
    tokens.push_back({true, index, {}});
  }
  tokens.push_back({false, 0, std::move(literal)});
  return tokens;
}
bool identifier(std::string_view name) {
  return !name.empty() && std::all_of(name.begin(), name.end(), [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
  });
}
struct Rune { unsigned code; std::size_t bytes; bool valid; };
Rune decode(std::string_view text, std::size_t i) {
  const unsigned c = static_cast<unsigned char>(text[i]);
  if (c < 128) return {c, 1, true};
  std::size_t n = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 :
                  c >= 0xf0 && c <= 0xf4 ? 4 : 0;
  if (!n || i + n > text.size()) return {c, 1, false};
  unsigned code = c & ((1u << (7 - n)) - 1);
  for (std::size_t j = 1; j < n; ++j) {
    unsigned b = static_cast<unsigned char>(text[i+j]);
    if ((b & 0xc0) != 0x80) return {c, 1, false};
    code = (code << 6) | (b & 0x3f);
  }
  if ((n == 2 && code < 128) || (n == 3 && code < 0x800) ||
      (n == 4 && code < 0x10000) || code > 0x10ffff ||
      (code >= 0xd800 && code <= 0xdfff)) return {c, 1, false};
  return {code, n, true};
}
std::string escaped(std::string_view input, bool json = false) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < input.size();) {
    const auto c = static_cast<unsigned char>(input[i]);
    const auto rune = decode(input, i);
    if (c >= 128) {
      if (rune.valid) out += input.substr(i, rune.bytes);
      else {
        out += json ? "\\u00" : "\\x";
        out += hex[c >> 4]; out += hex[c & 15];
      }
      i += rune.bytes;
      continue;
    }
    ++i;
    switch (c) {
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    case '\\': out += json ? "\\\\" : "\\"; break;
    case '"': out += json ? "\\\"" : "\""; break;
    default:
      if (c < 32 || c == 127) {
        out += json ? "\\u00" : "\\x";
        out += hex[c >> 4]; out += hex[c & 15];
      } else out += static_cast<char>(c);
    }
  }
  return out;
}
std::string quote(std::string_view input) { return "\"" + escaped(input, true) + "\""; }
unsigned width(unsigned c) {
  if ((c >= 0x300 && c <= 0x36f) || (c >= 0xfe00 && c <= 0xfe0f) || c == 0x200d)
    return 0;
  if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf) ||
      (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff) ||
      (c >= 0xfe10 && c <= 0xfe6f) || (c >= 0xff01 && c <= 0xff60) ||
      (c >= 0xffe0 && c <= 0xffe6) || (c >= 0x1f300 && c <= 0x1faff) ||
      (c >= 0x20000 && c <= 0x3fffd)) return 2;
  return 1;
}
struct Display { std::string text; std::vector<std::size_t> cells; std::size_t size = 0; };
Display display(std::string_view text, unsigned tab_width) {
  Display out;
  out.cells.resize(text.size() + 1);
  for (std::size_t i = 0; i < text.size();) {
    Rune r = decode(text, i);
    for (std::size_t j = 0; j < r.bytes; ++j) out.cells[i+j] = out.size;
    if (r.code == '\t') {
      auto count = tab_width - out.size % tab_width;
      out.text.append(count, ' '); out.size += count;
    } else if (!r.valid || r.code < 32 || r.code == 127) {
      std::string escaped_byte = escaped(text.substr(i, 1));
      if (!r.valid) {
        static constexpr char hex[] = "0123456789abcdef";
        escaped_byte = "\\x";
        escaped_byte += hex[r.code >> 4]; escaped_byte += hex[r.code & 15];
      }
      out.text += escaped_byte; out.size += escaped_byte.size();
    } else {
      out.text += text.substr(i, r.bytes); out.size += width(r.code);
    }
    i += r.bytes;
  }
  out.cells[text.size()] = out.size;
  return out;
}
void validateRange(const LocatedRange& range) {
  if (range.begin.file.empty() || range.begin.file != range.end.file ||
      range.begin.line == 0 || range.end.line == 0 ||
      range.begin.column == 0 || range.end.column == 0 ||
      std::make_pair(range.begin.line, range.begin.column) >
        std::make_pair(range.end.line, range.end.column))
    throw std::invalid_argument("diagnostic range must be ordered within one file");
}
void jsonPosition(std::ostream& out, const Position& pos) {
  if (pos.file.empty()) { out << "null"; return; }
  out << "{\"file\":" << quote(pos.file) << ",\"line\":" << pos.line
      << ",\"column\":" << pos.column << '}';
}
void jsonRange(std::ostream& out, const LocatedRange& range) {
  out << "{\"begin\":"; jsonPosition(out, range.begin);
  out << ",\"end\":"; jsonPosition(out, range.end); out << '}';
}
} // namespace

Catalog Catalog::load(std::istream& input) {
  Catalog catalog;
  std::string line;
  std::size_t number = 0;
  while (std::getline(input, line)) {
    ++number;
    if (number == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto begin = line.find_first_not_of(" \t");
    if (begin == std::string::npos || line[begin] == '#') continue;
    auto equal = line.find('=', begin);
    if (equal == std::string::npos)
      throw std::invalid_argument("language pack line " + std::to_string(number) + ": expected key=value");
    auto key = line.substr(begin, equal-begin);
    auto last = key.find_last_not_of(" \t");
    if (last != std::string::npos) key.resize(last+1);
    std::string value;
    for (std::size_t i = equal+1; i < line.size(); ++i) {
      if (line[i] != '\\') { value += line[i]; continue; }
      if (++i == line.size()) throw std::invalid_argument("trailing escape in language pack");
      switch (line[i]) {
      case 'n': value += '\n'; break;
      case 'r': value += '\r'; break;
      case 't': value += '\t'; break;
      case '\\': value += '\\'; break;
      default: throw std::invalid_argument("unsupported language pack escape");
      }
    }
    catalog.add(std::move(key), std::move(value));
  }
  if (input.bad() || (!input.eof() && input.fail())) throw std::runtime_error("cannot read language pack");
  return catalog;
}
void Catalog::add(std::string key, std::string value) {
  if (!identifier(key)) throw std::invalid_argument("invalid language pack key");
  for (std::size_t i = 0; i < value.size();) {
    auto rune = decode(value, i);
    if (!rune.valid) throw std::invalid_argument("language pack is not valid UTF-8");
    i += rune.bytes;
  }
  parse(value);
  if (!messages_.emplace(std::move(key), std::move(value)).second)
    throw std::invalid_argument("duplicate language pack key");
}
std::string Catalog::format(std::string_view key, std::string_view fallback,
                            const std::vector<std::string>& arguments) const {
  const auto baseline = parse(fallback);
  auto it = messages_.find(key);
  const auto tokens = it == messages_.end() ? baseline : parse(it->second);
  std::set<std::size_t> expected, actual;
  for (const auto& token : baseline) if (token.argument) expected.insert(token.index);
  for (const auto& token : tokens) if (token.argument) actual.insert(token.index);
  if (expected != actual) throw std::invalid_argument("translation argument mismatch: " + std::string(key));
  std::string out;
  std::vector<bool> used(arguments.size(), false);
  for (const auto& token : tokens) {
    if (!token.argument) out += token.text;
    else {
      if (token.index >= arguments.size()) throw std::invalid_argument("missing translated diagnostic argument");
      out += arguments[token.index]; used[token.index] = true;
    }
  }
  if (std::find(used.begin(), used.end(), false) != used.end())
    throw std::invalid_argument("unused translated diagnostic argument");
  return out;
}
std::string Catalog::render(const Diagnostic& diagnostic) const {
  // External already-formatted text is passed through, never parsed as a format.
  if (diagnostic.format.empty()) return diagnostic.message;
  return format(diagnostic.id, diagnostic.format, diagnostic.arguments);
}

std::string Catalog::render(const Note& note) const {
  return note.format.empty() ? note.message : format(note.id, note.format, note.arguments);
}

const char* levelName(Level level) noexcept {
  switch (level) {
  case Level::Ignored: return "ignored";
  case Level::Note: return "note";
  case Level::Remark: return "remark";
  case Level::Warning: return "warning";
  case Level::Error: return "error";
  case Level::Fatal: return "fatal error";
  }
  return "error";
}
const SourceManager::File& SourceManager::get(FileId id) const {
  if (id == 0 || id > files_.size()) throw std::out_of_range("invalid source file ID");
  return files_[id-1];
}
FileId SourceManager::addBuffer(std::string path, std::string text) {
  if (path.empty() || findFile(path)) throw std::invalid_argument("empty or duplicate source path");
  File file{std::move(path), std::move(text), {0}};
  for (std::size_t i = 0; i < file.text.size(); ++i)
    if (file.text[i] == '\n') file.lines.push_back(i+1);
  files_.push_back(std::move(file));
  return files_.size();
}
std::optional<FileId> SourceManager::findFile(std::string_view path) const {
  for (std::size_t i = 0; i < files_.size(); ++i)
    if (files_[i].path == path) return i+1;
  return std::nullopt;
}
Position SourceManager::resolve(SourceLocation loc) const {
  if (loc.file == 0 && loc.offset == 0) return {};
  const auto& file = get(loc.file);
  if (loc.offset > file.text.size()) throw std::out_of_range("source offset outside buffer");
  auto index = static_cast<std::size_t>(std::upper_bound(file.lines.begin(), file.lines.end(), loc.offset) - file.lines.begin() - 1);
  auto start = file.lines[index];
  auto end = index + 1 < file.lines.size() ? file.lines[index+1] - 1 : file.text.size();
  if (end > start && file.text[end-1] == '\r') --end;
  return {file.path, index+1, std::min(loc.offset, end)-start+1,
          file.text.substr(start, end-start), true};
}
LocatedRange SourceManager::resolveRange(SourceRange range) const {
  if (!range.begin.file || range.begin.file != range.end.file || range.begin.offset > range.end.offset)
    throw std::invalid_argument("source range must be ordered within one file");
  return {resolve(range.begin), resolve(range.end)};
}
SourceLocation SourceManager::location(FileId id, std::size_t line, std::size_t column) const {
  const auto& file = get(id);
  if (!line || line > file.lines.size() || !column) throw std::out_of_range("invalid source line/column");
  auto start = file.lines[line-1];
  auto end = line < file.lines.size() ? file.lines[line]-1 : file.text.size();
  if (end > start && file.text[end-1] == '\r') --end;
  if (column - 1 > end-start) throw std::out_of_range("source column outside line");
  return {id, start+column-1};
}
Position SourceManager::external(std::string file, std::size_t line, std::size_t column) const {
  if (file.empty() && (line || column)) throw std::invalid_argument("source coordinates require a file");
  if (!line && column) throw std::invalid_argument("source column requires a line");
  if (auto id = findFile(file); id && line && column) return resolve(location(*id, line, column));
  return {std::move(file), line, column, {}, false};
}

Registry::Registry() {
#define NVC_DIAGNOSTIC(symbol, level, category, group, format) \
  add({#symbol, Level::level, category, group, format});
#include "nvc/diagnostics/Diagnostics.def"
#undef NVC_DIAGNOSTIC
}
void Registry::add(Definition definition) {
  if (!identifier(definition.id) || definition.category.empty() ||
      (!definition.group.empty() && !identifier(definition.group)))
    throw std::invalid_argument("invalid diagnostic ID/category/warning group");
  parse(definition.format);
  std::string key = definition.id;
  if (!definitions_.emplace(std::move(key), std::move(definition)).second)
    throw std::invalid_argument("duplicate diagnostic ID");
}
const Definition& Registry::get(std::string_view id) const {
  auto it = definitions_.find(id);
  if (it == definitions_.end()) throw std::invalid_argument("unregistered diagnostic: " + std::string(id));
  return it->second;
}
DiagnosticBuilder::DiagnosticBuilder(const Definition& def, Position location)
    : diagnostic_{def.id, def.level, def.category, def.group, {}, std::move(location), {}, {}, {}, {}, {}, {}}, format_(def.format) {}
DiagnosticBuilder& DiagnosticBuilder::range(LocatedRange range) {
  validateRange(range); diagnostic_.ranges.push_back(std::move(range)); return *this;
}
DiagnosticBuilder& DiagnosticBuilder::fix(FixIt fix) {
  validateRange(fix.range); diagnostic_.fixes.push_back(std::move(fix)); return *this;
}
DiagnosticBuilder& DiagnosticBuilder::note(std::string message, Position location) {
  diagnostic_.notes.push_back({std::move(message), std::move(location), {}, {}, {}}); return *this;
}
DiagnosticBuilder& DiagnosticBuilder::note(Diagnostic diagnostic) {
  if (diagnostic.level != Level::Note || !diagnostic.notes.empty() || !diagnostic.fixes.empty() ||
      !diagnostic.ranges.empty() || !diagnostic.context.empty())
    throw std::invalid_argument("associated note must be a plain note diagnostic");
  diagnostic_.notes.push_back({std::move(diagnostic.message), std::move(diagnostic.location),
    std::move(diagnostic.id), std::move(diagnostic.format), std::move(diagnostic.arguments)});
  return *this;
}
DiagnosticBuilder& DiagnosticBuilder::context(Frame frame) {
  diagnostic_.context.push_back(std::move(frame)); return *this;
}
Diagnostic DiagnosticBuilder::build() const {
  Diagnostic out = diagnostic_;
  out.format = format_;
  out.arguments = arguments_;
  std::vector<bool> used(arguments_.size(), false);
  for (const auto& token : parse(format_)) {
    if (!token.argument) out.message += token.text;
    else {
      if (token.index >= arguments_.size()) throw std::invalid_argument("missing diagnostic argument");
      out.message += arguments_[token.index]; used[token.index] = true;
    }
  }
  if (std::find(used.begin(), used.end(), false) != used.end())
    throw std::invalid_argument("unused diagnostic argument");
  return out;
}
Failure::Failure(Diagnostic diagnostic) : diagnostics{std::move(diagnostic)} {}
Failure::Failure(std::vector<Diagnostic> values) : diagnostics(std::move(values)) {
  if (diagnostics.empty()) throw std::invalid_argument("failure requires a diagnostic");
}
Failure& Failure::addContext(Frame frame) {
  for (auto& diagnostic : diagnostics) diagnostic.context.insert(diagnostic.context.begin(), frame);
  return *this;
}
Failure& Result<void>::error() {
  if (!failure_) throw std::logic_error("successful result has no error");
  return *failure_;
}
const Failure& Result<void>::error() const {
  if (!failure_) throw std::logic_error("successful result has no error");
  return *failure_;
}

TextConsumer::TextConsumer(std::ostream& output, TextOptions options, Catalog catalog)
    : output_(output), options_(options), catalog_(std::move(catalog)) {
  if (!options.tab_width || options.tab_width > 64) throw std::invalid_argument("tab width must be 1..64");
}
void TextConsumer::message(const Position& pos, Level level, const std::string& text,
                           const std::string& suffix, const std::vector<LocatedRange>& ranges) {
  if (!pos.file.empty()) {
    output_ << escaped(pos.file);
    if (pos.line) { output_ << ':' << pos.line; if (pos.column) output_ << ':' << pos.column; }
    output_ << ": ";
  } else output_ << "nvc: ";
  const char* color = level == Level::Warning ? "\033[1;35m" :
                      level == Level::Error || level == Level::Fatal ? "\033[1;31m" : "\033[1;36m";
  if (options_.color) output_ << color;
  output_ << escaped(catalog_.format(std::string("ui.level.") + (level == Level::Fatal ? "fatal" : levelName(level)), levelName(level))) << ':';
  if (options_.color) output_ << "\033[0m";
  output_ << ' ' << escaped(text) << suffix << '\n';
  if (!pos.has_source || !pos.line || !pos.column) return;
  const auto view = display(pos.source_line, options_.tab_width);
  const auto byte = std::min(pos.column-1, pos.source_line.size());
  const auto caret = view.cells[byte];
  std::string marks(std::max(view.size, caret+1), ' ');
  for (const auto& range : ranges) {
    if (range.begin.file != pos.file || range.end.file != pos.file ||
        pos.line < range.begin.line || pos.line > range.end.line) continue;
    auto left = pos.line == range.begin.line ? std::min(range.begin.column-1, pos.source_line.size()) : 0;
    auto right = pos.line == range.end.line ? std::min(range.end.column-1, pos.source_line.size()) : pos.source_line.size();
    if (left <= right) for (auto cell = view.cells[left]; cell < view.cells[right]; ++cell) marks[cell] = '~';
  }
  marks[caret] = '^';
  while (!marks.empty() && marks.back() == ' ') marks.pop_back();
  const auto gutter = std::to_string(pos.line);
  output_ << ' ' << gutter << " | " << view.text << '\n'
          << std::string(gutter.size()+1, ' ') << " | ";
  if (options_.color) output_ << "\033[1;32m";
  output_ << marks;
  if (options_.color) output_ << "\033[0m";
  output_ << '\n';
}
void TextConsumer::handle(const Diagnostic& diagnostic) {
  std::string suffix = " [" + escaped(diagnostic.id);
  if (options_.show_category) suffix += ", " + escaped(diagnostic.category);
  if (!diagnostic.group.empty()) suffix += ", -W" + escaped(diagnostic.group);
  suffix += ']';
  message(diagnostic.location, diagnostic.level, catalog_.render(diagnostic), suffix, diagnostic.ranges);
  for (const auto& note : diagnostic.notes) message(note.location, Level::Note, catalog_.render(note), {});
  for (const auto& fix : diagnostic.fixes) {
    std::string action = catalog_.format("ui.fix.replace", "replace range with '%0'", {fix.replacement});
    if (fix.range.begin.line == fix.range.end.line && fix.range.begin.column == fix.range.end.column)
      action = catalog_.format("ui.fix.insert", "insert '%0'", {fix.replacement});
    else if (fix.replacement.empty()) action = catalog_.format("ui.fix.remove", "remove range");
    message(fix.range.begin, Level::Note, catalog_.format("ui.fix", "fix-it: %0", {action}), {}, {fix.range});
  }
  for (auto it = diagnostic.context.rbegin(); it != diagnostic.context.rend(); ++it)
    message(it->location, Level::Note, catalog_.format("ui.context", "while processing %0 '%1'", {catalog_.format("ui.kind." + it->kind, it->kind), it->name}), {});
}
void JsonConsumer::handle(const Diagnostic& d) {
  output_ << "{\"id\":" << quote(d.id) << ",\"level\":" << quote(levelName(d.level))
          << ",\"category\":" << quote(d.category) << ",\"group\":" << quote(d.group)
          << ",\"message\":" << quote(catalog_.render(d)) << ",\"location\":";
  jsonPosition(output_, d.location);
  output_ << ",\"ranges\":[";
  for (std::size_t i = 0; i < d.ranges.size(); ++i) { if (i) output_ << ','; jsonRange(output_, d.ranges[i]); }
  output_ << "],\"fixits\":[";
  for (std::size_t i = 0; i < d.fixes.size(); ++i) {
    if (i) output_ << ',';
    output_ << "{\"range\":"; jsonRange(output_, d.fixes[i].range);
    output_ << ",\"replacement\":" << quote(d.fixes[i].replacement) << '}';
  }
  output_ << "],\"notes\":[";
  for (std::size_t i = 0; i < d.notes.size(); ++i) {
    if (i) output_ << ',';
    output_ << "{\"message\":" << quote(catalog_.render(d.notes[i])) << ",\"location\":";
    jsonPosition(output_, d.notes[i].location); output_ << '}';
  }
  output_ << "],\"context\":[";
  for (std::size_t i = 0; i < d.context.size(); ++i) {
    if (i) output_ << ',';
    output_ << "{\"kind\":" << quote(d.context[i].kind) << ",\"name\":" << quote(d.context[i].name)
            << ",\"location\":"; jsonPosition(output_, d.context[i].location); output_ << '}';
  }
  output_ << "]}\n";
}
Engine::Engine(Consumer& consumer, EngineOptions options) : consumer_(consumer), options_(std::move(options)) {
  for (const auto& mapping : options_.warning_groups)
    if (!identifier(mapping.first) || (mapping.second != Level::Ignored && mapping.second != Level::Warning && mapping.second != Level::Error))
      throw std::invalid_argument("invalid warning-group mapping");
}
void Engine::emit(Diagnostic diagnostic) {
  if (stopped_) return;
  if (diagnostic.level == Level::Warning) {
    auto it = options_.warning_groups.find(diagnostic.group);
    if (it != options_.warning_groups.end()) diagnostic.level = it->second;
    // Explicit -Wno-error=<group> (Level::Warning) overrides global -Werror.
    if (diagnostic.level == Level::Warning && options_.warnings_as_errors && it == options_.warning_groups.end())
      diagnostic.level = Level::Error;
  }
  if (diagnostic.level == Level::Ignored) return;
  bool error = diagnostic.level == Level::Error || diagnostic.level == Level::Fatal;
  if (error && options_.error_limit && errors_ >= options_.error_limit) {
    Diagnostic limit = DiagnosticBuilder(Registry().get(id::error_limit)).build();
    consumer_.handle(limit); ++errors_; stopped_ = true; return;
  }
  consumer_.handle(diagnostic);
  if (error) ++errors_;
  if (diagnostic.level == Level::Warning) ++warnings_;
  if (diagnostic.level == Level::Fatal) stopped_ = true;
}
void Engine::emit(const Failure& failure) { for (const auto& diagnostic : failure.diagnostics) emit(diagnostic); }
void PipelineBuilder::addStage(std::string name, std::function<Result<void>()> run, Position location) {
  if (name.empty() || !run) throw std::invalid_argument("pipeline stage requires a name and callback");
  stages_.push_back({{"stage", std::move(name), std::move(location)}, std::move(run)});
}
void PipelineBuilder::addLegacyStage(std::string name, std::function<void()> run, Position location) {
  if (!run) throw std::invalid_argument("pipeline stage requires a callback");
  addStage(std::move(name), [run = std::move(run)] { run(); return Result<void>{}; }, std::move(location));
}
Result<void> PipelineBuilder::run() const {
  for (const auto& stage : stages_) {
    try {
      auto result = stage.run();
      if (!result) { result.error().addContext(stage.frame); return result; }
    } catch (const std::bad_alloc&) { throw; }
    catch (const std::exception& exception) {
      auto builder = DiagnosticBuilder(registry_.get(id::unhandled_exception));
      builder << exception.what();
      return Failure(builder.context(stage.frame).build());
    }
  }
  return {};
}
} // namespace nvc::diagnostics
