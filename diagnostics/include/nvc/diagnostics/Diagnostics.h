#pragma once

#include <cstddef>
#include <functional>
#include <istream>
#include <map>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace nvc::diagnostics {

enum class Level { Ignored, Note, Remark, Warning, Error, Fatal };
const char* levelName(Level level) noexcept;

// Offsets and columns are UTF-8 byte positions; offsets are zero-based,
// line/column are one-based. Rendering separately computes display cells.
using FileId = std::size_t;
struct SourceLocation { FileId file = 0; std::size_t offset = 0; };
struct SourceRange { SourceLocation begin, end; }; // half-open, same file
struct Position {
  std::string file;
  std::size_t line = 0, column = 0;
  std::string source_line; // owned snapshot; empty is also a valid empty line
  bool has_source = false;
};
struct LocatedRange { Position begin, end; };
struct FixIt { LocatedRange range; std::string replacement; };

class SourceManager final {
public:
  FileId addBuffer(std::string path, std::string text);
  std::optional<FileId> findFile(std::string_view path) const;
  Position resolve(SourceLocation location) const;
  LocatedRange resolveRange(SourceRange range) const;
  SourceLocation location(FileId file, std::size_t line, std::size_t column) const;
  // For external APIs that know coordinates but have no registered source.
  Position external(std::string file, std::size_t line, std::size_t column) const;
private:
  struct File { std::string path, text; std::vector<std::size_t> lines; };
  const File& get(FileId file) const;
  std::vector<File> files_;
};

struct Definition {
  std::string id;
  Level level = Level::Error;
  std::string category, group, format;
};
namespace id {
#define NVC_DIAGNOSTIC(symbol, level, category, group, format) \
  inline constexpr const char* symbol = #symbol;
#include "nvc/diagnostics/Diagnostics.def"
#undef NVC_DIAGNOSTIC
}

class Registry final {
public:
  Registry(); // registers only infrastructure diagnostics; no language rules
  void add(Definition definition); // duplicate IDs and invalid formats reject
  const Definition& get(std::string_view id) const;
private:
  std::map<std::string, Definition, std::less<>> definitions_;
};

struct Note {
  std::string message;
  Position location;
  std::string id, format;
  std::vector<std::string> arguments;
};
struct Frame { std::string kind, name; Position location; };
struct Diagnostic {
  std::string id;
  Level level = Level::Error;
  std::string category, group, message;
  Position location;
  std::vector<LocatedRange> ranges;
  std::vector<FixIt> fixes;
  std::vector<Note> notes;
  std::vector<Frame> context; // outermost -> innermost, rendered in reverse
  std::string format; // untranslated fallback and arguments retained for i18n
  std::vector<std::string> arguments;
};

// UTF-8 key=value packs. No process locale/global state; each sink chooses a pack.
// Unknown keys fall back to the registered English template. Argument indices
// must match the fallback, but translations may reorder/repeat arguments.
class Catalog final {
public:
  static Catalog load(std::istream& input);
  void add(std::string key, std::string value);
  std::string format(std::string_view key, std::string_view fallback,
                     const std::vector<std::string>& arguments = {}) const;
  std::string render(const Diagnostic& diagnostic) const;
  std::string render(const Note& note) const;
private:
  std::map<std::string, std::string, std::less<>> messages_;
};

// A builder owns its data. build() transfers it; destruction never emits.
// Explicit emission allows diagnostics to propagate without duplicate output.
class DiagnosticBuilder final {
public:
  explicit DiagnosticBuilder(const Definition& definition, Position location = {});
  template<class T> DiagnosticBuilder& operator<<(const T& argument) {
    std::ostringstream out;
    out << argument;
    arguments_.push_back(out.str());
    return *this;
  }
  DiagnosticBuilder& range(LocatedRange range);
  DiagnosticBuilder& fix(FixIt fix);
  DiagnosticBuilder& note(std::string message, Position location = {});
  DiagnosticBuilder& note(Diagnostic diagnostic);
  DiagnosticBuilder& context(Frame frame);
  Diagnostic build() const;
private:
  Diagnostic diagnostic_;
  std::string format_;
  std::vector<std::string> arguments_;
};

struct Failure {
  std::vector<Diagnostic> diagnostics;
  explicit Failure(Diagnostic diagnostic);
  explicit Failure(std::vector<Diagnostic> diagnostics);
  Failure& addContext(Frame frame);
};

template<class T> class [[nodiscard]] Result final {
public:
  Result(T value) : storage_(std::move(value)) {}
  Result(Failure failure) : storage_(std::move(failure)) {}
  bool ok() const noexcept { return std::holds_alternative<T>(storage_); }
  explicit operator bool() const noexcept { return ok(); }
  T& value() { return std::get<T>(storage_); }
  const T& value() const { return std::get<T>(storage_); }
  Failure& error() { return std::get<Failure>(storage_); }
  const Failure& error() const { return std::get<Failure>(storage_); }
private:
  std::variant<T, Failure> storage_;
};
template<> class [[nodiscard]] Result<void> final {
public:
  Result() = default;
  Result(Failure failure) : failure_(std::move(failure)) {}
  bool ok() const noexcept { return !failure_; }
  explicit operator bool() const noexcept { return ok(); }
  Failure& error();
  const Failure& error() const;
private:
  std::optional<Failure> failure_;
};

class Consumer {
public:
  virtual ~Consumer() = default;
  virtual void handle(const Diagnostic& diagnostic) = 0;
};
class CollectingConsumer final : public Consumer {
public:
  void handle(const Diagnostic& diagnostic) override { diagnostics.push_back(diagnostic); }
  std::vector<Diagnostic> diagnostics;
};
struct TextOptions {
  bool color = false; // caller chooses; no terminal probing or global state
  bool show_category = true;
  unsigned tab_width = 8;
};
class TextConsumer final : public Consumer {
public:
  TextConsumer(std::ostream& output, TextOptions options = {}, Catalog catalog = {});
  void handle(const Diagnostic& diagnostic) override;
private:
  void message(const Position&, Level, const std::string&, const std::string& suffix,
               const std::vector<LocatedRange>& ranges = {});
  std::ostream& output_;
  TextOptions options_;
  Catalog catalog_;
};
// One complete JSON object per line, including notes, ranges and fix-its.
class JsonConsumer final : public Consumer {
public:
  explicit JsonConsumer(std::ostream& output, Catalog catalog = {})
      : output_(output), catalog_(std::move(catalog)) {}
  void handle(const Diagnostic& diagnostic) override;
private:
  std::ostream& output_;
  Catalog catalog_;
};
struct EngineOptions {
  bool warnings_as_errors = false;
  std::size_t error_limit = 20; // zero means unlimited
  std::map<std::string, Level> warning_groups;
};
class Engine final {
public:
  Engine(Consumer& consumer, EngineOptions options = {});
  void emit(Diagnostic diagnostic);
  void emit(const Failure& failure);
  std::size_t errorCount() const noexcept { return errors_; }
  std::size_t warningCount() const noexcept { return warnings_; }
  bool hasError() const noexcept { return errors_ != 0; }
  bool stopped() const noexcept { return stopped_; }
private:
  Consumer& consumer_;
  EngineOptions options_;
  std::size_t errors_ = 0, warnings_ = 0;
  bool stopped_ = false;
};

// No dependency on any team's PassManager/AST/IR. Adapters register closures.
// A failed stage stops the pipeline; it returns owned diagnostics to its caller.
class PipelineBuilder final {
public:
  explicit PipelineBuilder(const Registry& registry) : registry_(registry) {}
  void addStage(std::string name, std::function<Result<void>()> run,
                Position location = {});
  void addLegacyStage(std::string name, std::function<void()> run,
                      Position location = {});
  Result<void> run() const;
private:
  struct Stage { Frame frame; std::function<Result<void>()> run; };
  const Registry& registry_;
  std::vector<Stage> stages_;
};

} // namespace nvc::diagnostics
