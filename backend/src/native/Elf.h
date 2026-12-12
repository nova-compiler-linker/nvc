#pragma once

#include "Object.h"

#include <algorithm>
#include <map>
#include <utility>

namespace nova::backend::native {
namespace elf {

// ELF64 little-endian ET_REL. Avoid <elf.h> (host-specific) and never
// reinterpret a host struct as file bytes. Section ordinals are assigned
// here, not by the selector, and no empty relocation tables are necessary.
enum SectionType : unsigned {
  Null = 0,
  Progbits = 1,
  Symtab = 2,
  Strtab = 3,
  Rela = 4,
  Nobits = 8
};
enum SectionFlag : unsigned { Write = 1, Alloc = 2, Exec = 4, InfoLink = 0x40 };
constexpr unsigned HeaderSize = 64;
constexpr unsigned SectionHeaderSize = 64;
constexpr unsigned SymbolSize = 24;
constexpr unsigned RelaSize = 24;

inline std::uint32_t index32(std::uint64_t n) {
  if (n >= UINT32_MAX)
    throw std::runtime_error("ELF table exceeds 32-bit index limit");
  return static_cast<std::uint32_t>(n);
}

inline std::uint32_t appendName(Bytes &table, const std::string &name) {
  if (name.empty() || name.find('\0') != std::string::npos)
    throw std::runtime_error("empty or invalid ELF name");
  const auto offset = index32(table.size());
  if (name.size() >= UINT32_MAX - offset)
    throw std::runtime_error("ELF string table too large");
  table.insert(table.end(), name.begin(), name.end());
  table.push_back(0);
  return offset;
}

struct OutputSection {
  std::string name;
  unsigned type = Null;
  unsigned flags = 0;
  unsigned alignment = 0;
  unsigned entrySize = 0;
  unsigned link = 0;
  unsigned info = 0;
  std::uint32_t nameOffset = 0;
  std::uint64_t fileOffset = 0;
  std::uint64_t reservation = 0;

  // Program sections are borrowed during serialization. Metadata tables
  // are owned so a growing section list never invalidates a byte pointer.
  const Bytes *source = nullptr;
  Bytes metadata;

  const Bytes &contents() const { return source ? *source : metadata; }
  std::uint64_t size() const {
    return type == Nobits ? reservation : contents().size();
  }
};

class Writer {
  std::vector<OutputSection> sections{1}; // SHN_UNDEF
  std::map<Segment, unsigned> segmentIndex;
  std::map<std::string, std::uint32_t> symbolIndex;
  unsigned symtab = 0, strtab = 0, shstrtab = 0;

  unsigned addSection(std::string name, unsigned type, unsigned flags,
                      unsigned alignment, unsigned entrySize = 0) {
    if (!validAlignment(alignment) || alignment > 4096)
      throw std::runtime_error("invalid native section alignment for " + name);
    if (sections.size() >= 0xfeff)
      throw std::runtime_error("ELF extended section counts are not supported");
    const auto index = static_cast<unsigned>(sections.size());
    auto &s = sections.emplace_back();
    s.name = std::move(name);
    s.type = type;
    s.flags = flags;
    s.alignment = alignment;
    s.entrySize = entrySize;
    return index;
  }

  void payload(Segment segment, const char *name, unsigned flags,
               const Section &src) {
    const unsigned i = addSection(name, Progbits, flags, src.alignment);
    sections[i].source = &src.bytes;
    segmentIndex.emplace(segment, i);
  }

  std::uint32_t addSymbol(const Symbol &symbol) {
    const auto &name = symbol.name;
    unsigned sectionIndex = 0;
    if (symbol.section != Segment::Undefined) {
      sectionIndex = segmentIndex.at(symbol.section);
      const auto sectionSize = sections[sectionIndex].size();
      if (symbol.offset > sectionSize ||
          symbol.size > sectionSize - symbol.offset)
        throw std::runtime_error("ELF symbol outside its section: " + name);
      const auto kind =
          symbol.section == Segment::Text ? Symbol::Function : Symbol::Object;
      if (symbol.type != kind)
        throw std::runtime_error(
            "ELF symbol kind does not match its section: " + name);
    } else if (symbol.local || symbol.size || symbol.offset ||
               symbol.type != Symbol::Unspecified) {
      throw std::runtime_error("invalid undefined ELF symbol: " + name);
    }
    auto &out = sections[symtab].metadata;
    const auto index = index32(out.size() / SymbolSize);
    if (!symbolIndex.emplace(name, index).second)
      throw std::runtime_error("duplicate ELF symbol: " + name);
    put(out, appendName(sections[strtab].metadata, name), 4);
    put(out, (symbol.local ? 0 : 0x10u) | symbol.type,
        1);         // STB_LOCAL / STB_GLOBAL
    put(out, 0, 1); // STV_DEFAULT
    put(out, sectionIndex, 2);
    put(out, symbol.offset, 8);
    put(out, symbol.size, 8);
    return index;
  }

  void addRelocations(Segment segment, const Section &src) {
    if (src.relocations.empty())
      return;
    const auto target = segmentIndex.at(segment);
    const auto id = addSection(".rela" + sections[target].name, Rela, InfoLink,
                               8, RelaSize);
    auto &table = sections[id];
    table.link = symtab;
    table.info = target;
    index32(src.relocations.size());
    std::size_t end = 0;
    for (const auto &r : src.relocations) {
      const bool code = segment == Segment::Text;
      if (code ? (r.type != Relocation::PC32 && r.type != Relocation::PLT32)
               : r.type != Relocation::Absolute64)
        throw std::runtime_error("invalid relocation kind in " + table.name);
      const std::size_t width = code ? 4 : 8;
      if (r.offset < end || r.offset > src.bytes.size() ||
          width > src.bytes.size() - r.offset)
        throw std::runtime_error("overlapping or out-of-range relocation in " +
                                 table.name);
      end = r.offset + width;
      for (auto i = r.offset; i != end; ++i)
        if (src.bytes[i])
          throw std::runtime_error("nonzero RELA placeholder in " + table.name);
      auto found = symbolIndex.find(r.symbol);
      const auto sym = found != symbolIndex.end()
                           ? found->second
                           : addSymbol({r.symbol, Segment::Undefined, 0, 0,
                                        false, Symbol::Unspecified});
      put(table.metadata, r.offset, 8);
      put(table.metadata, (std::uint64_t(sym) << 32) | r.type, 8);
      put(table.metadata, static_cast<std::uint64_t>(r.addend), 8);
    }
  }

  static void pad(Bytes &out, unsigned alignment) {
    const auto offset = alignedOffset(out.size(), alignment);
    if (offset > out.max_size())
      throw std::runtime_error("ELF output exceeds host buffer limit");
    out.resize(static_cast<std::size_t>(offset), 0);
  }

  static void writeHeader(Bytes &out, const OutputSection &s) {
    put(out, s.nameOffset, 4);
    put(out, s.type, 4);
    put(out, s.flags, 8);
    put(out, 0, 8); // address assigned by NVLD
    put(out, s.fileOffset, 8);
    put(out, s.size(), 8);
    put(out, s.link, 4);
    put(out, s.info, 4);
    put(out, s.alignment, 8);
    put(out, s.entrySize, 8);
  }

public:
  explicit Writer(const Program &p) {
    payload(Segment::Text, ".text", Alloc | Exec, p.text);
    payload(Segment::Rodata, ".rodata", Alloc, p.rodata);
    payload(Segment::Data, ".data", Alloc | Write, p.data);
    const auto bss = addSection(".bss", Nobits, Alloc | Write, p.bss.alignment);
    sections[bss].reservation = p.bss.size;
    segmentIndex.emplace(Segment::Bss, bss);
    addSection(".note.GNU-stack", Progbits, 0, 1);
    symtab = addSection(".symtab", Symtab, 0, 8, SymbolSize);
    strtab = addSection(".strtab", Strtab, 0, 1);
    shstrtab = addSection(".shstrtab", Strtab, 0, 1);

    sections[symtab].link = strtab;
    sections[symtab].metadata.resize(SymbolSize, 0); // STN_UNDEF
    sections[strtab].metadata.push_back(0);
    sections[shstrtab].metadata.push_back(0);
    // Stable traversal, locals first. Undefined externals are interned in
    // first-use order only after all definitions have entered the table.
    for (const auto &symbol : p.symbols)
      if (symbol.local)
        addSymbol(symbol);
    sections[symtab].info =
        index32(sections[symtab].metadata.size() / SymbolSize);
    for (const auto &symbol : p.symbols)
      if (!symbol.local)
        addSymbol(symbol);
    addRelocations(Segment::Text, p.text);
    addRelocations(Segment::Rodata, p.rodata);
    addRelocations(Segment::Data, p.data);
    for (std::size_t i = 1; i < sections.size(); ++i)
      sections[i].nameOffset =
          appendName(sections[shstrtab].metadata, sections[i].name);
  }

  Bytes serialize() {
    Bytes out(HeaderSize, 0);
    for (std::size_t i = 1; i < sections.size(); ++i) {
      auto &section = sections[i];
      pad(out, section.alignment);
      section.fileOffset = out.size();
      if (section.type == Nobits)
        continue;
      const auto &bytes = section.contents();
      out.insert(out.end(), bytes.begin(), bytes.end());
    }
    pad(out, 8);
    const auto sectionTable = out.size();
    for (const auto &section : sections)
      writeHeader(out, section);
    Bytes header{0x7f, 'E', 'L', 'F',
                 2,    1,   1,   0}; // ELF64, little-endian, System V
    header.resize(16, 0);
    put(header, 1, 2);  // ET_REL
    put(header, 62, 2); // EM_X86_64
    put(header, 1, 4);
    put(header, 0, 8);
    put(header, 0, 8);
    put(header, sectionTable, 8);
    put(header, 0, 4);
    put(header, HeaderSize, 2);
    put(header, 0, 2);
    put(header, 0, 2);
    put(header, SectionHeaderSize, 2);
    put(header, sections.size(), 2);
    put(header, shstrtab, 2);
    std::copy(header.begin(), header.end(), out.begin());
    return out;
  }
};
} // namespace elf

inline Bytes emitElf(const Program &program) {
  return elf::Writer(program).serialize();
}
} // namespace nova::backend::native
