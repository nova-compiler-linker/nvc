// SourceManager: owns source buffers and maps byte offsets to line/column.
//
// Nova source files are UTF-8 byte streams (规范 §1.1). Line/column numbers are
// derived from content on demand; columns count Unicode code points so that
// diagnostics align with what the user sees in an editor.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nova {

// Internal 0-based index into SourceManager. Contract FileIds are assigned by
// the contract emitter (1-based); this type is frontend-internal only.
using FileIndex = std::uint32_t;

struct SourceRange {
  FileIndex file = 0;
  std::uint32_t begin = 0; // byte offset, inclusive
  std::uint32_t end = 0;   // byte offset, exclusive
  bool valid() const { return end >= begin; }
};

struct LineCol {
  std::uint32_t line = 0; // 1-based
  std::uint32_t column = 0; // 1-based, in code points
};

class SourceManager {
public:
  // Registers a buffer. Returns its FileIndex. Duplicate paths are allowed
  // (the compiler may revisit a file); each registration gets a new index.
  FileIndex addFile(std::string displayPath, std::string utf8Content);

  std::size_t fileCount() const { return files_.size(); }
  const std::string& displayPath(FileIndex f) const { return files_[f]->path; }
  const std::string& content(FileIndex f) const { return files_[f]->content; }
  std::uint32_t fileSize(FileIndex f) const { return static_cast<std::uint32_t>(files_[f]->content.size()); }

  // Converts a byte offset to 1-based line and code-point column.
  LineCol lineCol(FileIndex f, std::uint32_t offset) const;

  // Extracts the text of a range for diagnostic rendering. Clamps to file.
  std::string textInRange(FileIndex f, std::uint32_t begin, std::uint32_t end) const;

private:
  struct FileData {
    std::string path;
    std::string content;
    mutable bool lineIndexBuilt = false;
    mutable std::vector<std::uint32_t> lineStarts; // byte offset of each line start
    void buildLineIndex() const;
  };
  std::vector<std::unique_ptr<FileData>> files_;
};

} // namespace nova
