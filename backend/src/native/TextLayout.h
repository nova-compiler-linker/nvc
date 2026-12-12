#pragma once

#include "Object.h"

#include <algorithm>
#include <map>
#include <utility>

namespace nova::backend::native {

// Only local branches and alignment paddings have variable size. Keep this
// list in emission order, with the near-width encoding as the source layout.
// RIP-relative external references are NOT branch fixups: only their offsets
// move. Their symbols and signed addends remain the linker's responsibility.
class TextLayout {
  struct Fragment {
    std::size_t offset, length;
    unsigned alignment; // 0 for a jump
    int condition;      // -1 for JMP
    std::string label;

    bool shortForm = false;
    std::size_t finalOffset = 0, finalLength = 0;
    std::size_t end() const { return offset + length; }
    std::size_t finalEnd() const { return finalOffset + finalLength; }
  };
  struct Anchor {
    std::size_t offset, fragmentCount;
  };
  std::map<std::string, Anchor> labels;
  std::vector<Fragment> fragments;

  void calculate() {
    std::size_t input = 0, output = 0;
    for (auto &f : fragments) {
      f.finalOffset = output + (f.offset - input);
      f.finalLength = f.alignment ? alignedOffset(f.finalOffset, f.alignment) -
                                        f.finalOffset
                      : f.shortForm ? 2
                                    : f.length;
      input = f.end();
      output = f.finalEnd();
    }
  }

  // Track the side of zero-length alignment directives explicitly: if a
  // preceding jump shrinks, previously empty padding may become nonempty.
  std::size_t translate(Anchor anchor) const {
    if (!anchor.fragmentCount)
      return anchor.offset;
    const auto &before = fragments.at(anchor.fragmentCount - 1);
    if (anchor.offset < before.end())
      throw std::logic_error("text anchor inside a variable-size instruction");
    return before.finalEnd() + (anchor.offset - before.end());
  }

  std::size_t translate(std::size_t offset, bool exclusiveEnd = false) const {
    auto next =
        exclusiveEnd
            ? std::lower_bound(
                  fragments.begin(), fragments.end(), offset,
                  [](const Fragment &f, auto pos) { return f.offset < pos; })
            : std::upper_bound(
                  fragments.begin(), fragments.end(), offset,
                  [](auto pos, const Fragment &f) { return pos < f.end(); });
    return translate(
        {offset, static_cast<std::size_t>(next - fragments.begin())});
  }

  std::int64_t distance(const Fragment &f) const {
    auto target = labels.find(f.label);
    if (target == labels.end())
      throw std::runtime_error("unknown x86 branch label: " + f.label);
    return static_cast<std::int64_t>(translate(target->second)) -
           static_cast<std::int64_t>(f.finalEnd());
  }

  void plan(bool relax) {
    for (auto &f : fragments)
      f.shortForm = relax && !f.alignment;
    // A widening may put another jump out of range. Never shorten it again,
    // even if padding later changes. Bound passes on pathological CFGs and
    // fall back to the universally valid near layout, not a partial solution.
    for (unsigned iteration = 0; iteration < 32; ++iteration) {
      calculate();
      bool changed = false;
      for (auto &f : fragments) {
        if (!f.shortForm)
          continue;
        const auto delta = distance(f);
        if (delta < INT8_MIN || delta > INT8_MAX) {
          f.shortForm = false;
          changed = true;
        }
      }
      if (!changed)
        return;
    }
    for (auto &f : fragments)
      f.shortForm = false;
    calculate();
  }

  void encode(Bytes &bytes, const Fragment &f) const {
    if (f.alignment) {
      bytes.insert(bytes.end(), f.finalLength, 0x90);
      return;
    }
    const auto delta = distance(f);
    if (f.shortForm) {
      if (delta < INT8_MIN || delta > INT8_MAX)
        throw std::logic_error("relaxed branch exceeds rel8");
      bytes.push_back(f.condition == -1 ? 0xeb : 0x70 + f.condition);
      put(bytes, static_cast<std::uint64_t>(delta), 1);
    } else {
      if (delta < INT32_MIN || delta > INT32_MAX)
        throw std::runtime_error("x86-64 local displacement exceeds rel32");
      if (f.condition == -1) {
        bytes.push_back(0xe9);
      } else {
        bytes.push_back(0x0f);
        bytes.push_back(0x80 + f.condition);
      }
      put(bytes, static_cast<std::uint64_t>(delta), 4);
    }
  }

public:
  void bind(const std::string &label, std::size_t offset) {
    if (!labels.emplace(label, Anchor{offset, fragments.size()}).second)
      throw std::runtime_error("duplicate x86 label: " + label);
  }

  void align(Bytes &bytes, unsigned alignment) {
    const std::size_t target = alignedOffset(bytes.size(), alignment);
    fragments.push_back(
        {bytes.size(), target - bytes.size(), alignment, -1, {}});
    bytes.resize(target, 0x90);
  }

  void branch(Bytes &bytes, const std::string &label, int condition) {
    if (condition < -1 || condition > 15)
      throw std::logic_error("invalid branch condition");
    const std::size_t length = condition == -1 ? 5 : 6;
    fragments.push_back({bytes.size(), length, 0, condition, label});
    bytes.resize(bytes.size() + length, 0);
  }

  void resolve(Program &program, bool relax) {
    auto &text = program.text;
    if (text.bytes.size() > INT32_MAX)
      throw std::runtime_error("text exceeds static small code model");
    if (fragments.empty())
      return;
    plan(relax);

    Bytes finalText;
    finalText.reserve(text.bytes.size());
    std::size_t cursor = 0;
    for (const auto &f : fragments) {
      finalText.insert(finalText.end(), text.bytes.begin() + cursor,
                       text.bytes.begin() + f.offset);
      encode(finalText, f);
      if (finalText.size() != f.finalEnd())
        throw std::logic_error("inconsistent x86-64 fragment length");
      cursor = f.end();
    }
    finalText.insert(finalText.end(), text.bytes.begin() + cursor,
                     text.bytes.end());

    for (auto &r : text.relocations)
      r.offset = translate(r.offset);
    for (auto &symbol : program.symbols) {
      if (symbol.section != Segment::Text)
        continue;
      if (symbol.offset > text.bytes.size() ||
          symbol.size > text.bytes.size() - symbol.offset)
        throw std::logic_error("invalid pre-layout function extent");
      const auto begin = translate(symbol.offset);
      const auto end =
          symbol.size ? translate(symbol.offset + symbol.size, true) : begin;
      if (begin > end || end > finalText.size())
        throw std::logic_error("invalid relaxed function extent");
      symbol.offset = begin;
      symbol.size = end - begin;
    }
    text.bytes.swap(finalText);
    fragments.clear();
    labels.clear();
  }
};
} // namespace nova::backend::native
