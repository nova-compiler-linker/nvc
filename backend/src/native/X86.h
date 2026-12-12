#pragma once

#include "Object.h"
#include "Schedule.h"
#include "TextLayout.h"
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace nova::backend::native {
enum Reg {
  AX,
  CX,
  DX,
  BX,
  SP,
  BP,
  SI,
  DI,
  R8,
  R9,
  R10,
  R11,
  R12,
  R13,
  R14,
  R15
};
class X86 {
  Program &p;
  Section &s;
  TextLayout layout;
  const bool optimize, schedule, relax;
  RegisterWindow pending;

  static std::uint32_t gpr(Reg reg) { return std::uint32_t(1) << reg; }
  static std::uint32_t xmm(unsigned reg) {
    if (reg >= 16)
      throw std::logic_error("invalid SSE register");
    return std::uint32_t(1) << (16 + reg);
  }

  void flushSchedule() { pending.flush(p); }
  void sched(std::string line, std::uint32_t reads, std::uint32_t writes,
             unsigned latency = 1) {
    if (schedule)
      pending.append(p, std::move(line), reads, writes, latency);
    else
      log(line);
  }

  static const char *name(Reg r, unsigned w) {
    static const char *const names[][16] = {
        {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil", "r8b", "r9b",
         "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"},
        {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di", "r8w", "r9w", "r10w",
         "r11w", "r12w", "r13w", "r14w", "r15w"},
        {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "r8d", "r9d",
         "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"},
        {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9",
         "r10", "r11", "r12", "r13", "r14", "r15"}};
    return names[w == 1 ? 0 : w == 2 ? 1 : w == 4 ? 2 : 3][r];
  }
  static std::string reg(Reg r, unsigned w = 8) {
    return "%" + std::string(name(r, w));
  }
  static char suffix(unsigned w) {
    return w == 1 ? 'b' : w == 2 ? 'w' : w == 4 ? 'l' : 'q';
  }
  static std::string mem(int off, Reg base) {
    return std::to_string(off) + "(" + reg(base) + ")";
  }
  void log(const std::string &line) {
    flushSchedule();
    p.assembly << '\t' << line << '\n';
  }
  void rex(bool w, unsigned r, unsigned b, bool byte = false) {
    const unsigned v = (w ? 8 : 0) | ((r >> 3) << 2) | (b >> 3);
    if (v || byte)
      emit(0x40 | v);
  }
  void prefix(unsigned w, Reg r, Reg b) {
    if (w == 2)
      emit(0x66);
    rex(w == 8, r, b, w == 1 && ((r & 7) >= 4 || (b & 7) >= 4));
  }
  void mod(unsigned mode, unsigned r, unsigned b) {
    emit((mode << 6) | ((r & 7) << 3) | (b & 7));
  }
  void addr(Reg r, Reg base, int off) {
    // RBP/R13 cannot encode mod=00 without becoming a disp32 addressing
    // form. RSP/R12 require SIB even when the displacement is absent.
    const bool noDisp = optimize && !off && (base & 7) != 5;
    const bool disp8 = optimize && off >= INT8_MIN && off <= INT8_MAX;
    mod(noDisp ? 0 : disp8 ? 1 : 2, r, base);
    if ((base & 7) == 4)
      emit(0x24);
    if (!noDisp)
      put(s.bytes, static_cast<std::uint32_t>(off), disp8 ? 1 : 4);
  }

public:
  explicit X86(Program &program, bool opt, bool enableSchedule = false,
               bool enableRelax = false)
      : p(program), s(p.text), optimize(opt), schedule(enableSchedule),
        relax(enableRelax) {}
  void emit(unsigned byte) {
    s.bytes.push_back(static_cast<std::uint8_t>(byte));
  }
  std::size_t size() const { return s.bytes.size(); }
  void align(std::uint64_t requested) {
    if (!validAlignment(requested) || requested > 4096)
      throw std::runtime_error("unsupported native code alignment");
    const auto a = static_cast<unsigned>(requested);
    flushSchedule();
    s.alignment = std::max(s.alignment, a);
    p.assembly << "\t.balign " << a << ",0x90\n";
    layout.align(s.bytes, a);
  }
  void label(const std::string &id) {
    flushSchedule();
    layout.bind(id, size());
    p.assembly << id << ":\n";
  }
  void resolve() {
    flushSchedule();
    layout.resolve(p, relax);
  }
  void move(Reg dest, Reg src, unsigned w = 8) {
    // movl to itself still zero-extends the high half of the register.
    if (dest == src && w != 4)
      return;
    sched("mov" + std::string(1, suffix(w)) + " " + reg(src, w) + ", " +
              reg(dest, w),
          gpr(src) | (w < 4 ? gpr(dest) : 0), gpr(dest));
    prefix(w, src, dest);
    emit(w == 1 ? 0x88 : 0x89);
    mod(3, src, dest);
  }
  void imm(Reg dest, std::uint64_t val) {
    if (optimize && val <= UINT32_MAX) {
      sched("movl $" + std::to_string(val) + ", " + reg(dest, 4), 0, gpr(dest));
      rex(false, 0, dest);
      emit(0xb8 + (dest & 7));
      put(s.bytes, val, 4);
      return;
    }
    if (optimize && val >= UINT64_MAX - INT32_MAX) {
      sched("movq $" + std::to_string(static_cast<std::int64_t>(val)) + ", " +
                reg(dest),
            0, gpr(dest));
      rex(true, 0, dest);
      emit(0xc7);
      mod(3, 0, dest);
      put(s.bytes, val, 4);
      return;
    }
    sched("movabsq $" + std::to_string(static_cast<std::int64_t>(val)) + ", " +
              reg(dest),
          0, gpr(dest));
    rex(true, 0, dest);
    emit(0xb8 + (dest & 7));
    put(s.bytes, val, 8);
  }
  void load(Reg dest, Reg base, int off, unsigned w = 8) {
    if (w == 1 || w == 2) {
      log(std::string(w == 1 ? "movzbl " : "movzwl ") + mem(off, base) + ", " +
          reg(dest, 4));
      rex(false, dest, base);
      emit(0x0f);
      emit(w == 1 ? 0xb6 : 0xb7);
    } else {
      log("mov" + std::string(1, suffix(w)) + " " + mem(off, base) + ", " +
          reg(dest, w));
      prefix(w, dest, base);
      emit(0x8b);
    }
    addr(dest, base, off);
  }
  void store(Reg base, int off, Reg src, unsigned w = 8) {
    log("mov" + std::string(1, suffix(w)) + " " + reg(src, w) + ", " +
        mem(off, base));
    prefix(w, src, base);
    emit(w == 1 ? 0x88 : 0x89);
    addr(src, base, off);
  }
  void lea(Reg dest, Reg base, int off) {
    sched("leaq " + mem(off, base) + ", " + reg(dest), gpr(base), gpr(dest));
    rex(true, dest, base);
    emit(0x8d);
    addr(dest, base, off);
  }
  void leaSymbol(Reg dest, const std::string &symbol) {
    log("leaq " + asmSymbol(symbol) + "(%rip), " + reg(dest));
    rex(true, dest, 0);
    emit(0x8d);
    mod(0, dest, 5);
    s.relocations.push_back({size(), symbol, Relocation::PC32, -4});
    put(s.bytes, 0, 4);
  }
  void binary(const std::string &mnemonic, unsigned opcode, Reg dest, Reg src,
              unsigned w) {
    log(mnemonic + suffix(w) + " " + reg(src, w) + ", " + reg(dest, w));
    prefix(w, src, dest);
    emit(w == 1 ? opcode - 1 : opcode);
    mod(3, src, dest);
  }
  void multiply(Reg dest, Reg src, unsigned w) {
    log("imul" + std::string(1, suffix(w)) + " " + reg(src, w) + ", " +
        reg(dest, w));
    prefix(w, dest, src);
    emit(0x0f);
    emit(0xaf);
    mod(3, dest, src);
  }
  // MUL consumes AX and writes DX:AX (or their wider aliases) plus CF/OF.
  void unsignedMultiply(Reg src, unsigned w) {
    if (w != 2 && w != 4 && w != 8)
      throw std::logic_error("invalid unsigned multiply width");
    log("mul" + std::string(1, suffix(w)) + " " + reg(src, w));
    prefix(w, AX, src);
    emit(0xf7);
    mod(3, 4, src);
  }
  void signedDividend(unsigned w) {
    log(w == 8 ? "cqto" : "cltd");
    if (w == 8)
      emit(0x48);
    emit(0x99);
  }
  void divide(Reg divisor, unsigned w, bool sign) {
    log(std::string(sign ? "idiv" : "div") + suffix(w) + " " + reg(divisor, w));
    prefix(w, AX, divisor);
    emit(0xf7);
    mod(3, sign ? 7 : 6, divisor);
  }
  void signExtend(Reg dest, Reg src, unsigned from) {
    log(std::string(from == 1   ? "movsbq "
                    : from == 2 ? "movswq "
                                : "movslq ") +
        reg(src, from) + ", " + reg(dest));
    rex(true, dest, src, from == 1 && (src & 7) >= 4);
    if (from == 4)
      emit(0x63);
    else {
      emit(0x0f);
      emit(from == 1 ? 0xbe : 0xbf);
    }
    mod(3, dest, src);
  }
  void literalOp(const std::string &mnemonic, unsigned ext, Reg r,
                 std::int32_t n, unsigned w = 8) {
    if (!n && (ext == 0 || ext == 5))
      return;
    log(mnemonic + suffix(w) + " $" + std::to_string(n) + ", " + reg(r, w));
    const bool imm8 = optimize && n >= INT8_MIN && n <= INT8_MAX;
    prefix(w, AX, r);
    emit(w == 1 ? 0x80 : imm8 ? 0x83 : 0x81);
    mod(3, ext, r);
    put(s.bytes, static_cast<std::uint32_t>(n),
        (w == 1 || imm8) ? 1
        : w == 2         ? 2
                         : 4);
  }
  void shift(unsigned ext, Reg r, unsigned w, const char *mnemonic) {
    log(std::string(mnemonic) + suffix(w) + " %cl, " + reg(r, w));
    prefix(w, AX, r);
    emit(w == 1 ? 0xd2 : 0xd3);
    mod(3, ext, r);
  }
  void shiftImmediate(unsigned ext, Reg r, unsigned w, unsigned count,
                      const char *mnemonic) {
    if (!count)
      return;
    log(std::string(mnemonic) + suffix(w) + " $" + std::to_string(count) +
        ", " + reg(r, w));
    prefix(w, AX, r);
    emit(w == 1 ? 0xc0 : 0xc1);
    mod(3, ext, r);
    emit(count);
  }
  static const char *condition(unsigned cc) {
    static const char *const cc_names[] = {"o",  "no", "b",  "ae", "e", "ne",
                                           "be", "a",  "s",  "ns", "p", "np",
                                           "l",  "ge", "le", "g"};
    if (cc > 15)
      throw std::logic_error("invalid x86 condition code");
    return cc_names[cc];
  }
  void set(unsigned cc, Reg r) {
    log(std::string("set") + condition(cc) + " " + reg(r, 1));
    rex(false, 0, r, (r & 7) >= 4);
    emit(0x0f);
    emit(0x90 + cc);
    mod(3, 0, r);
    log("movzbl " + reg(r, 1) + ", " + reg(r, 4));
    rex(false, r, r, (r & 7) >= 4);
    emit(0x0f);
    emit(0xb6);
    mod(3, r, r);
  }
  void jump(const std::string &id, int cc = -1) {
    if (cc < -1 || cc > 15)
      throw std::logic_error("invalid jump condition");
    log(cc == -1 ? "jmp " + id : std::string("j") + condition(cc) + " " + id);
    layout.branch(s.bytes, id, cc);
  }
  void call(const std::string &symbol) {
    log("call " + asmSymbol(symbol));
    emit(0xe8);
    s.relocations.push_back({size(), symbol, Relocation::PLT32, -4});
    put(s.bytes, 0, 4);
  }
  void call(Reg r) {
    log("call *" + reg(r));
    rex(false, 0, r);
    emit(0xff);
    mod(3, 2, r);
  }
  void zero32(Reg r) {
    sched("movl " + reg(r, 4) + ", " + reg(r, 4), gpr(r), gpr(r));
    rex(false, r, r);
    emit(0x89);
    mod(3, r, r);
  }
  void toXmm(unsigned dest, Reg src) {
    sched("movq " + reg(src) + ", %xmm" + std::to_string(dest), gpr(src),
          xmm(dest), 2);
    emit(0x66);
    rex(true, dest, src);
    emit(0x0f);
    emit(0x6e);
    mod(3, dest, src);
  }
  void fromXmm(Reg dest, unsigned src) {
    sched("movq %xmm" + std::to_string(src) + ", " + reg(dest), xmm(src),
          gpr(dest), 2);
    emit(0x66);
    rex(true, src, dest);
    emit(0x0f);
    emit(0x7e);
    mod(3, src, dest);
  }
  void floatOp(const char *mnemonic, unsigned opcode, unsigned dest,
               unsigned src) {
    sched(std::string(mnemonic) + " %xmm" + std::to_string(src) + ", %xmm" +
              std::to_string(dest),
          xmm(src) | xmm(dest), xmm(dest), opcode == 0x5e ? 12 : 4);
    emit(0xf2);
    rex(false, dest, src);
    emit(0x0f);
    emit(opcode);
    mod(3, dest, src);
  }
  void fcompare(unsigned lhs, unsigned rhs) {
    log("ucomisd %xmm" + std::to_string(rhs) + ", %xmm" + std::to_string(lhs));
    emit(0x66);
    rex(false, lhs, rhs);
    emit(0x0f);
    emit(0x2e);
    mod(3, lhs, rhs);
  }
  void intToDouble(unsigned dest, Reg src) {
    sched("cvtsi2sdq " + reg(src) + ", %xmm" + std::to_string(dest), gpr(src),
          xmm(dest), 3);
    emit(0xf2);
    rex(true, dest, src);
    emit(0x0f);
    emit(0x2a);
    mod(3, dest, src);
  }
  void doubleToInt(Reg dest, unsigned src) {
    sched("cvttsd2siq %xmm" + std::to_string(src) + ", " + reg(dest), xmm(src),
          gpr(dest), 3);
    emit(0xf2);
    rex(true, dest, src);
    emit(0x0f);
    emit(0x2c);
    mod(3, dest, src);
  }
  void push(Reg r) {
    log("pushq " + reg(r));
    rex(false, 0, r);
    emit(0x50 + (r & 7));
  }
  void pop(Reg r) {
    log("popq " + reg(r));
    rex(false, 0, r);
    emit(0x58 + (r & 7));
  }
  void ret() {
    log("retq");
    emit(0xc3);
  }
  void trap() {
    log("ud2");
    emit(0x0f);
    emit(0x0b);
  }
};
} // namespace nova::backend::native
