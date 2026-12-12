#pragma once

#include "llvm/IR/Attributes.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace nova::backend::native::abi {

enum class Eightbyte : std::uint8_t { None, Integer, Sse, Memory };

struct TypeClass {
  std::array<Eightbyte, 2> words{};
  unsigned count = 0;
  unsigned size = 0;
  unsigned align = 1;
  bool memory() const { return words[0] == Eightbyte::Memory; }
};

// This boundary consumes lowered LLVM signatures, not C source types.
// In particular a direct LLVM struct argument is a sequence of legalized
// field values; Clang's SysV source-level register rollback is represented
// separately, e.g. by an explicit 'byval' parameter on a pointer.
inline TypeClass classify(llvm::Type *type, const llvm::DataLayout &layout) {
  const auto scalar = [](llvm::Type *t) {
    if (t->isDoubleTy())
      return Eightbyte::Sse;
    if (t->isIntegerTy(1) || t->isIntegerTy(8) || t->isIntegerTy(16) ||
        t->isIntegerTy(32) || t->isIntegerTy(64) ||
        (t->isPointerTy() && t->getPointerAddressSpace() == 0))
      return Eightbyte::Integer;
    return Eightbyte::Memory;
  };
  if (type->isVoidTy())
    return {};
  if (const auto kind = scalar(type); kind != Eightbyte::Memory)
    return {
        {kind, Eightbyte::None},
        1,
        static_cast<unsigned>(layout.getTypeStoreSize(type).getFixedValue()),
        static_cast<unsigned>(layout.getABITypeAlign(type).value())};

  auto *s = llvm::dyn_cast<llvm::StructType>(type);
  if (s && !s->isOpaque() && !s->isPacked() && s->getNumElements() >= 1 &&
      s->getNumElements() <= 2) {
    TypeClass out;
    out.count = s->getNumElements();
    for (unsigned i = 0; i != out.count; ++i) {
      auto *field = s->getElementType(i);
      const bool eightbyte =
          field->isIntegerTy(64) || field->isDoubleTy() ||
          (field->isPointerTy() && field->getPointerAddressSpace() == 0);
      if (!eightbyte)
        return {{Eightbyte::Memory, Eightbyte::None}, 0, 0, 1};
      out.words[i] = scalar(field);
    }
    const auto *sl = layout.getStructLayout(s);
    if (sl->getSizeInBytes().getFixedValue() == out.count * 8 &&
        (out.count == 1 || sl->getElementOffset(1).getFixedValue() == 8)) {
      out.size = out.count * 8;
      out.align = static_cast<unsigned>(layout.getABITypeAlign(type).value());
      return out;
    }
  }
  return {{Eightbyte::Memory, Eightbyte::None}, 0, 0, 1};
}

struct Location {
  Eightbyte kind = Eightbyte::None;
  unsigned word = 0;
  // Index in the corresponding register bank, or byte offset in outgoing
  // stack arguments (zero is immediately above the return address on entry).
  unsigned index = 0;
  bool onStack = false;
};
struct ArgLocation {
  TypeClass type;
  std::array<Location, 2> regs{};
  unsigned regCount = 0; // includes stack pieces
  bool stack = false;    // no part is passed in a register
  unsigned stackOffset = 0;
  unsigned byvalBytes = 0; // nonzero means a caller-owned stack copy
};
struct CallLayout {
  std::vector<ArgLocation> args;
  unsigned stackBytes = 0; // does not include the caller's end padding
  unsigned sseUsed = 0;
};

inline CallLayout arguments(llvm::FunctionType *fn,
                            const llvm::DataLayout &layout,
                            llvm::AttributeList attrs) {
  if (fn->isVarArg())
    throw std::runtime_error("variadic LLVM signatures are not supported");
  CallLayout result;
  result.args.reserve(fn->getNumParams());
  unsigned gp = 0;
  for (auto *type : fn->params()) {
    ArgLocation location;
    location.type = classify(type, layout);
    if (location.type.memory() || location.type.count == 0)
      throw std::runtime_error("unsupported lowered SysV argument type");
    const auto index = unsigned(result.args.size());
    if (auto *object = attrs.getParamByValType(index)) {
      // byval is already the source ABI's memory classification. It occupies
      // no argument registers; the callee receives an address into this copy.
      if (!type->isPointerTy() || type->getPointerAddressSpace() != 0 ||
          !object->isSized())
        throw std::runtime_error("unsupported byval object");
      const auto bytes = layout.getTypeAllocSize(object);
      if (bytes.isScalable() || !bytes.getFixedValue() ||
          bytes.getFixedValue() > 65536)
        throw std::runtime_error("byval object must be 1..65536 bytes");
      const auto required = attrs.getParamAlignment(index)
                                .value_or(layout.getABITypeAlign(object))
                                .value();
      if (required > 16)
        throw std::runtime_error("byval alignment above 16 is unsupported");
      const unsigned align = std::max(8u, unsigned(required));
      location.stackOffset = (result.stackBytes + align - 1) & ~(align - 1);
      location.stack = true;
      location.byvalBytes = unsigned(bytes.getFixedValue());
      result.stackBytes =
          (location.stackOffset + location.byvalBytes + 7u) & ~7u;
      if (result.stackBytes > 16 * 1024 * 1024)
        throw std::runtime_error("outgoing SysV argument area exceeds limit");
      result.args.push_back(location);
      continue;
    }
    bool haveStack = false;
    location.stack = true;
    for (unsigned word = 0; word < location.type.count; ++word) {
      const auto kind = location.type.words[word];
      auto &used = kind == Eightbyte::Sse ? result.sseUsed : gp;
      const unsigned capacity = kind == Eightbyte::Sse ? 8 : 6;
      auto &piece = location.regs[location.regCount++];
      if (used < capacity) {
        piece = {kind, word, used++, false};
        location.stack = false;
      } else {
        if (!haveStack)
          location.stackOffset = result.stackBytes;
        haveStack = true;
        piece = {kind, word, result.stackBytes, true};
        if (result.stackBytes >= 16 * 1024 * 1024)
          throw std::runtime_error("outgoing SysV argument area exceeds limit");
        result.stackBytes += 8;
      }
    }
    result.args.push_back(location);
  }
  return result;
}

} // namespace nova::backend::native::abi
