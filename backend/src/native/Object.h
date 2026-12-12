#pragma once

#include <cstddef>
#include <cstdint>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace nova::backend::native {

using Bytes = std::vector<std::uint8_t>;

inline void put(Bytes &out, std::uint64_t value, unsigned size) {
  if (size > 8)
    throw std::logic_error("invalid scalar width in object emission");
  for (unsigned i = 0; i < size; ++i)
    out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

inline bool validAlignment(std::uint64_t alignment) {
  return alignment != 0 && (alignment & (alignment - 1)) == 0;
}

inline std::uint64_t alignedOffset(std::uint64_t value,
                                   std::uint64_t alignment) {
  if (!validAlignment(alignment) || value > UINT64_MAX - (alignment - 1))
    throw std::runtime_error("invalid or overflowing section alignment");
  return (value + alignment - 1) & ~(alignment - 1);
}

struct Relocation {
  // x86-64 RELA numbers. The implicit relocation field is always zero.
  enum Kind : unsigned { Absolute64 = 1, PC32 = 2, PLT32 = 4 };
  std::size_t offset;
  std::string symbol;
  unsigned type;
  std::int64_t addend;
};

struct Section {
  Bytes bytes;
  std::vector<Relocation> relocations;
  unsigned alignment = 1;
};

// A zero-fill reservation has neither payload nor relocations. In particular,
// reserving a large global must not allocate an equally large compiler buffer.
struct ZeroFill {
  std::uint64_t size = 0;
  unsigned alignment = 1;
};

enum class Segment { Undefined, Text, Rodata, Data, Bss };
struct Symbol {
  enum Kind : unsigned { Unspecified = 0, Object = 1, Function = 2 };
  std::string name;
  Segment section;
  std::uint64_t offset, size;
  bool local;
  unsigned type;
};

struct Program {
  Section text, rodata, data;
  ZeroFill bss;
  std::vector<Symbol> symbols;
  std::ostringstream assembly;
  const bool emitAssembly;

  explicit Program(bool wantAssembly = true) : emitAssembly(wantAssembly) {
    // Embedders may have installed a locale that groups decimal digits.
    assembly.imbue(std::locale::classic());
    if (!wantAssembly)
      assembly.setstate(std::ios_base::failbit);
  }
};

inline std::string asmSymbol(const std::string &name) {
  return "\"" + name + "\"";
}
} // namespace nova::backend::native
