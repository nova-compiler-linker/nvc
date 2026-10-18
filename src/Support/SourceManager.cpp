#include "nova/Support/SourceManager.h"

#include <algorithm>

namespace nova {

FileIndex SourceManager::addFile(std::string displayPath, std::string utf8Content) {
  auto data = std::make_unique<FileData>();
  data->path = std::move(displayPath);
  data->content = std::move(utf8Content);
  files_.push_back(std::move(data));
  return static_cast<FileIndex>(files_.size() - 1);
}

void SourceManager::FileData::buildLineIndex() const {
  if (lineIndexBuilt) return;
  lineStarts.reserve(1 + content.size() / 32);
  lineStarts.push_back(0);
  const std::string& s = content;
  for (std::uint32_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '\n') {
      lineStarts.push_back(i + 1);
    } else if (c == '\r') {
      // \r\n counts as one break; a lone \r is also a line break (§1.1 [2]).
      if (i + 1 < s.size() && s[i + 1] == '\n') continue;
      lineStarts.push_back(i + 1);
    }
  }
  lineIndexBuilt = true;
}

LineCol SourceManager::lineCol(FileIndex f, std::uint32_t offset) const {
  if (f >= files_.size()) return {1, 1};
  const FileData& fd = *files_[f];
  fd.buildLineIndex();
  offset = std::min<std::uint32_t>(offset, static_cast<std::uint32_t>(fd.content.size()));
  LineCol out;
  // Binary search for the greatest lineStart <= offset.
  std::size_t lo = 0, hi = fd.lineStarts.size();
  while (lo + 1 < hi) {
    std::size_t mid = (lo + hi) / 2;
    if (fd.lineStarts[mid] <= offset) lo = mid; else hi = mid;
  }
  out.line = static_cast<std::uint32_t>(lo + 1);
  // Column: count code points between line start and offset.
  std::uint32_t p = fd.lineStarts[lo];
  std::uint32_t col = 1;
  while (p < offset && p < fd.content.size()) {
    unsigned char c = static_cast<unsigned char>(fd.content[p]);
    std::uint32_t step = 1;
    if ((c & 0x80u) == 0x00u) step = 1;
    else if ((c & 0xE0u) == 0xC0u) step = 2;
    else if ((c & 0xF0u) == 0xE0u) step = 3;
    else if ((c & 0xF8u) == 0xF0u) step = 4;
    if (p + step > offset) break;
    p += step;
    ++col;
  }
  out.column = col;
  return out;
}

std::string SourceManager::textInRange(FileIndex f, std::uint32_t begin, std::uint32_t end) const {
  if (f >= files_.size()) return {};
  const std::string& s = files_[f]->content;
  if (begin >= s.size()) return {};
  if (end > s.size()) end = static_cast<std::uint32_t>(s.size());
  if (end <= begin) return {};
  std::string out = s.substr(begin, end - begin);
  for (char& c : out) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  return out;
}

} // namespace nova
