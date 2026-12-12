// No LLVM required. Check exact instruction boundaries, including transitions
// where a zero-byte alignment becomes visible after shrinking a prior jump.
#include "Elf.h"
#include "X86.h"
#include <iostream>

using namespace nova::backend::native;

namespace {
void check(bool result, const char *what) {
  if (!result)
    throw std::runtime_error(what);
}

template <class Test> void mustReject(const char *description, Test test) {
  try {
    test();
  } catch (const std::runtime_error &) {
    return;
  }
  throw std::runtime_error(description);
}

void checkBranchWidth() {
  for (int cc : {-1, 4, 15}) {
    const unsigned nearSize = cc == -1 ? 5 : 6;
    const unsigned shortOpcode = cc == -1 ? 0xeb : 0x70 + cc;
    for (unsigned gap : {0u, 126u, 127u, 128u}) {
      Program p;
      X86 x(p, true, false, true);
      x.jump("back", cc);
      for (unsigned i = 0; i < gap; ++i)
        x.emit(0x90);
      x.label("back");
      x.resolve();
      auto &bytes = p.text.bytes;
      const bool shortForm = gap <= 127;
      check(bytes.size() == gap + (shortForm ? 2 : nearSize),
            "forward jump size");
      check(bytes[shortForm ? 1 : nearSize - 4] == gap, "forward jump offset");
      if (shortForm)
        check(bytes.front() == shortOpcode, "wrong short jump condition");
    }
    for (unsigned gap : {0u, 126u, 127u}) {
      Program p;
      X86 x(p, true, false, true);
      x.label("loop");
      for (unsigned i = 0; i < gap; ++i)
        x.emit(0x90);
      x.jump("loop", cc);
      x.resolve();
      auto &bytes = p.text.bytes;
      const bool shortForm = gap <= 126;
      check(bytes.size() == gap + (shortForm ? 2 : nearSize),
            "backward jump size");
      const auto disp = static_cast<std::uint8_t>(0 - bytes.size());
      check(bytes[bytes.size() - (shortForm ? 1 : 4)] == disp,
            "backward jump offset");
    }
  }
}

void checkMultipleRounds() {
  // A initially spans 127 bytes. B must first widen to reach its target,
  // placing A's target out of short reach too.
  Program p;
  X86 x(p, true, false, true);
  x.jump("a");
  x.jump("b");
  for (int i = 0; i < 125; ++i)
    x.emit(0x90);
  x.label("a");
  for (int i = 0; i < 3; ++i)
    x.emit(0x90);
  x.label("b");
  x.resolve();
  auto &bytes = p.text.bytes;
  check(bytes.size() == 138 && bytes[0] == 0xe9 && bytes[1] == 130 &&
            bytes[5] == 0xe9 && bytes[6] == 128,
        "dependent branches not widened to a fixed point");
}

void checkTextAnchors() {
  Program p;
  X86 x(p, true, false, true);
  x.align(16);
  x.jump("other");
  for (int i = 0; i < 11; ++i)
    x.emit(0x90);
  p.symbols.push_back({"f", Segment::Text, 0, 16, false, Symbol::Function});
  x.align(16); // 0 bytes before relaxation, 3 bytes after
  x.label("other");
  const auto begin = x.size();
  x.jump("call", 4);
  x.label("call");
  x.call("external");
  x.ret();
  p.symbols.push_back(
      {"g", Segment::Text, begin, x.size() - begin, false, Symbol::Function});
  x.resolve();
  check(p.symbols[0].size == 13 && p.symbols[1].offset == 16 &&
            p.symbols[1].size == 8,
        "symbol extent or function alignment changed");
  check(p.text.bytes[1] == 14 && p.text.relocations.at(0).offset == 19 &&
            p.text.bytes.at(18) == 0xe8,
        "label or relocation was not rebased");
  check(!emitElf(p).empty(), "rebased object not serializable");
}

void checkSchedulingAndAddressing() {
  Program p;
  X86 x(p, true, true, true);
  // One idle register and one critical path. The later AX write is an
  // anti-dependency; it must not be scheduled before the initial AX read.
  x.imm(BX, 11);
  x.toXmm(3, AX);
  x.toXmm(4, CX);
  x.floatOp("divsd", 0x5e, 3, 4);
  x.fromXmm(DX, 3);
  x.imm(AX, 7);
  x.store(BP, -8, DX);
  for (unsigned i = 0; i < 50; ++i)
    x.imm(BX, i);
  x.resolve();
  const auto assembly = p.assembly.str();
  const auto read = assembly.find("movq %rax, %xmm3");
  const auto write = assembly.find("movl $7, %eax");
  const auto spill = assembly.find("movq %rdx, -8(%rbp)");
  check(read == 1 && read < write && write < spill &&
            spill < assembly.find("movl $0, %ebx") &&
            assembly.find("movl $49, %ebx") != std::string::npos,
        "incorrect scheduler ordering, barriers or flush");
  check(p.text.bytes.at(0) == 0x66 && p.text.bytes.at(3) == 0x6e,
        "scheduled instruction bytes do not match assembly");
  Program q;
  X86 y(q, true);
  y.load(AX, BP, 0);
  y.load(AX, R13, 0);
  y.load(AX, SP, 0);
  y.load(AX, R12, 0);
  y.load(AX, DI, -128);
  y.load(AX, DI, 128);
  y.move(AX, AX, 4);
  y.resolve();
  const Bytes expected{0x48, 0x8b, 0x45, 0x00, 0x49, 0x8b, 0x45, 0x00,
                       0x48, 0x8b, 0x04, 0x24, 0x49, 0x8b, 0x04, 0x24,
                       0x48, 0x8b, 0x47, 0x80, 0x48, 0x8b, 0x87, 0x80,
                       0x00, 0x00, 0x00, 0x89, 0xc0};
  check(q.text.bytes == expected,
        "invalid ModRM, SIB, displacement width or zero extension");
}

void checkValidation() {
  Program p;
  p.data.bytes.resize(8);
  p.data.relocations = {{1, "a", 1, 0}};
  mustReject("out-of-range relocation accepted", [&] { emitElf(p); });
  p.data.relocations = {{0, "a", 1, 0}, {0, "b", 1, 0}};
  mustReject("overlapping relocations accepted", [&] { emitElf(p); });
  p.data.relocations = {{0, "a", 2, 0}};
  mustReject("incorrect relocation kind accepted", [&] { emitElf(p); });
  p.data.relocations = {{0, "a", 1, 0}};
  p.data.bytes[7] = 1;
  mustReject("nonzero RELA field accepted", [&] { emitElf(p); });
  p.data.relocations.clear();
  p.data.alignment = 3;
  mustReject("alignment accepted", [&] { emitElf(p); });
  p.data.alignment = 8;
  p.symbols = {{"item", Segment::Data, 1, 8, false, Symbol::Object}};
  mustReject("out-of-range symbol accepted", [&] { emitElf(p); });
  p.symbols[0].offset = 0;
  p.symbols.push_back(p.symbols[0]);
  mustReject("duplicate symbol accepted", [&] { emitElf(p); });
  mustReject("offset wrapped", [] { alignedOffset(UINT64_MAX, 8); });
  X86 x(p, true, false, true);
  mustReject("over-aligned code accepted", [&] { x.align(8192); });
  x.jump("missing");
  mustReject("unknown label accepted", [&] { x.resolve(); });
}
} // namespace

int main() {
  try {
    checkBranchWidth();
    checkMultipleRounds();
    checkTextAnchors();
    checkSchedulingAndAddressing();
    checkValidation();
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
