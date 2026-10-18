#include "nova/Support/Diagnostic.h"

#include <algorithm>

namespace nova {

void DiagnosticEngine::report(Severity sev, const char* code, std::string message,
                              SourceRange range) {
  report(sev, code, std::move(message), range, {});
}

void DiagnosticEngine::report(Severity sev, const char* code, std::string message,
                              SourceRange range, std::vector<Diagnostic> notes) {
  Diagnostic d;
  d.severity = sev;
  d.code = code ? code : "";
  d.message = std::move(message);
  d.range = range;
  d.notes = std::move(notes);
  diags_.push_back(std::move(d));
}

static const char* severityName(Severity s) {
  switch (s) {
    case Severity::Note: return "note";
    case Severity::Warning: return "warning";
    case Severity::Error: return "error";
    case Severity::Fatal: return "fatal error";
  }
  return "error";
}

std::string DiagnosticEngine::render(const Diagnostic& d) const {
  std::string out;
  if (d.range.valid() && d.range.file < sm_.fileCount()) {
    LineCol lc = sm_.lineCol(d.range.file, d.range.begin);
    out += sm_.displayPath(d.range.file);
    out += ":" + std::to_string(lc.line) + ":" + std::to_string(lc.column) + ": ";
  } else {
    out += "<nova>: ";
  }
  out += severityName(d.severity);
  if (!d.code.empty()) out += "[" + d.code + "]";
  out += ": " + d.message;
  if (d.range.valid() && d.range.file < sm_.fileCount()) {
    std::string line = sm_.textInRange(d.range.file, d.range.begin,
                                       d.range.end > d.range.begin ? d.range.end : d.range.begin + 1);
    if (!line.empty() && line.size() <= 120) {
      out += "  [";
      out += line;
      out += "]";
    }
  }
  return out;
}

void DiagnosticEngine::renderAll(std::string& out) const {
  for (const Diagnostic& d : diags_) {
    out += render(d);
    out += '\n';
    for (const Diagnostic& n : d.notes) {
      out += "  ";
      out += render(n);
      out += '\n';
    }
  }
}

bool DiagnosticEngine::hasErrors() const {
  return std::any_of(diags_.begin(), diags_.end(), [](const Diagnostic& d) {
    return d.severity == Severity::Error || d.severity == Severity::Fatal;
  });
}

} // namespace nova
