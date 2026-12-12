#pragma once

#include "Object.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/GlobalVariable.h"
#include <algorithm>

namespace nova::backend::native {

namespace globals {
// .s and .o use the same flattened bytes, including all padding and relocation
// addends. Emit arrays in chunks rather than issuing a directive per byte.
inline void printInitializer(std::ostream &out, const Section &section,
                             std::size_t cursor, std::size_t firstRelocation) {
  auto rel = firstRelocation;
  while (cursor < section.bytes.size()) {
    const auto end = rel == section.relocations.size()
                         ? section.bytes.size()
                         : section.relocations[rel].offset;
    if (cursor > end || end > section.bytes.size())
      throw std::logic_error("invalid global initializer relocation");
    while (cursor < end) {
      if (!section.bytes[cursor]) {
        const auto first = cursor;
        while (cursor < end && !section.bytes[cursor])
          ++cursor;
        out << "\t.zero " << cursor - first << '\n';
      } else {
        const auto count = std::min<std::size_t>(16, end - cursor);
        out << "\t.byte ";
        for (std::size_t i = 0; i < count; ++i)
          out << (i ? "," : "") << unsigned(section.bytes[cursor++]);
        out << '\n';
      }
    }
    if (rel == section.relocations.size())
      break;
    const auto &r = section.relocations[rel++];
    if (r.type != Relocation::Absolute64 || section.bytes.size() - cursor < 8)
      throw std::logic_error("expected an eight-byte global relocation");
    out << "\t.quad " << asmSymbol(r.symbol);
    if (r.addend != 0)
      out << (r.addend > 0 ? "+" : "") << r.addend;
    out << '\n';
    cursor += 8;
  }
}
} // namespace globals

// The selector supplies its validated symbol namespace and scalar initializer
// lowering. Object placement does not rely on the host's types or alignment.
inline void emitGlobal(const llvm::GlobalVariable &g,
                       const llvm::DataLayout &dl, Program &program,
                       std::string (*symbolName)(const llvm::GlobalValue &),
                       void (*flatten)(const llvm::Constant *, llvm::Type *,
                                       const llvm::DataLayout &, Section &,
                                       std::size_t)) {
  if (g.isThreadLocal() || g.getAddressSpace() != 0 || g.hasComdat() ||
      g.hasSection())
    throw std::runtime_error(
        "TLS, custom sections, and COMDAT globals are not supported: " +
        g.getName().str());
  if (g.isDeclaration())
    return;
  const auto name = symbolName(g);
  auto *type = g.getValueType();
  if (!type->isSized() || dl.getTypeAllocSize(type).isScalable())
    throw std::runtime_error("unsupported global layout: " + name);
  const auto size = dl.getTypeAllocSize(type).getFixedValue();
  const auto alignment = std::max(g.getAlign().valueOrOne().value(),
                                  dl.getABITypeAlign(type).value());
  // Small-model cap, per input section. Final address reachability across
  // objects can only be checked by the linker. Bound materialized data
  // separately from reservations to keep compiler use predictable.
  const bool zeroFill = !g.isConstant() && g.getInitializer()->isNullValue();
  const auto segment = zeroFill         ? Segment::Bss
                       : g.isConstant() ? Segment::Rodata
                                        : Segment::Data;
  auto &data = g.isConstant() ? program.rodata : program.data;
  const auto start =
      alignedOffset(zeroFill ? program.bss.size : data.bytes.size(), alignment);
  const std::uint64_t limit = zeroFill ? INT32_MAX : 64u * 1024u * 1024u;
  if (alignment > 4096 || start > limit || size > limit - start)
    throw std::runtime_error("global section exceeds supported limits: " +
                             name);

  const auto firstRelocation = data.relocations.size();
  if (zeroFill) {
    program.bss.alignment =
        std::max(program.bss.alignment, unsigned(alignment));
    program.bss.size = start + size;
  } else {
    data.alignment = std::max(data.alignment, unsigned(alignment));
    data.bytes.resize(start + size, 0);
    flatten(g.getInitializer(), type, dl, data, start);
  }
  program.symbols.push_back(
      {name, segment, start, size, g.hasLocalLinkage(), Symbol::Object});
  if (!program.emitAssembly)
    return;

  const auto label = asmSymbol(name);
  auto &out = program.assembly;
  out << (zeroFill         ? "\t.bss\n"
          : g.isConstant() ? "\t.section .rodata\n"
                           : "\t.data\n")
      << "\t.balign " << alignment << '\n'
      << (g.hasLocalLinkage() ? "\t.local " : "\t.globl ") << label << '\n'
      << "\t.type " << label << ", @object\n"
      << label << ":\n";
  if (zeroFill) {
    if (size)
      out << "\t.zero " << size << '\n';
  } else {
    globals::printInitializer(out, data, start, firstRelocation);
  }
  out << "\t.size " << label << ", " << size << '\n';
}
} // namespace nova::backend::native
