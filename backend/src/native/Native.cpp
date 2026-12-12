#include "Native.h"
#include "Elf.h"
#include "FrameLayout.h"
#include "Global.h"
#include "X86.h"
#include "nova/backend/CodeGen.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace nova::backend::native {
namespace {
using namespace llvm;
[[noreturn]] void reject(const std::string &what) {
  throw std::runtime_error(what);
}
constexpr unsigned maxStorage = 16u * 1024 * 1024;

constexpr std::array<Reg, 2> intResult{AX, DX};

unsigned bits(Type *t) {
  if (t->isPointerTy() && t->getPointerAddressSpace() == 0)
    return 64;
  if (t->isIntegerTy()) {
    auto n = t->getIntegerBitWidth();
    if (n == 1 || n == 8 || n == 16 || n == 32 || n == 64)
      return n;
  }
  if (t->isDoubleTy())
    return 64;
  reject("unsupported scalar type (need i1/i8/i16/i32/i64, double or "
         "address-space-zero pointer)");
}
unsigned width(Type *t) { return std::max(1u, bits(t) / 8); }
unsigned allocSize(const DataLayout &dl, Type *t) {
  if (!t->isSized())
    reject("unsized object type");
  const auto n = dl.getTypeAllocSize(t);
  if (n.isScalable() || n.getFixedValue() > maxStorage)
    reject("oversized or scalable allocation");
  return static_cast<unsigned>(n.getFixedValue());
}
std::string symbolName(const GlobalValue &v) {
  // Keep UTF-8 Nova identifiers unchanged in ELF. Quote all external
  // names in assembly and reject bytes that could escape the quotes.
  auto n = v.getName();
  if (n.empty() || n == "." || n.starts_with(".L__nova_native_") ||
      !std::all_of(n.begin(), n.end(), [](unsigned char c) {
        return c >= 32 && c != 127 && c != '"' && c != '\\';
      }))
    reject("unsupported ELF symbol spelling: " + n.str());
  return n.str();
}
void checkLinkage(const GlobalValue &v) {
  if (!(v.hasLocalLinkage() || v.hasExternalLinkage()) ||
      v.getVisibility() != GlobalValue::DefaultVisibility)
    reject("unsupported linkage or visibility for " + v.getName().str());
}
std::pair<const GlobalValue *, std::int64_t> address(const Constant *c,
                                                     const DataLayout &dl) {
  if (auto *v = dyn_cast<GlobalValue>(c))
    return {v, 0};
  if (auto *e = dyn_cast<ConstantExpr>(c)) {
    if (e->getOpcode() == Instruction::BitCast)
      return address(e->getOperand(0), dl);
    if (auto *gep = dyn_cast<GEPOperator>(e)) {
      APInt off(64, 0);
      if (!gep->accumulateConstantOffset(dl, off))
        reject("nonconstant GEP initializer");
      auto [v, k] = address(cast<Constant>(gep->getPointerOperand()), dl);
      return {v, static_cast<std::int64_t>(static_cast<std::uint64_t>(k) +
                                           off.getZExtValue())};
    }
  }
  reject("unsupported static pointer initializer");
}
void flatten(const Constant *c, Type *t, const DataLayout &dl, Section &s,
             std::size_t at) {
  if (c->isNullValue())
    return;
  auto byteWrite = [&](std::uint64_t val, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
      s.bytes.at(at + i) = static_cast<std::uint8_t>(val >> (8 * i));
  };
  if (auto *i = dyn_cast<ConstantInt>(c)) {
    const auto w = width(t);
    byteWrite(i->getZExtValue(), w);
    return;
  }
  if (auto *f = dyn_cast<ConstantFP>(c)) {
    if (!t->isDoubleTy())
      reject("only double global floating-point constants are supported");
    byteWrite(f->getValueAPF().bitcastToAPInt().getZExtValue(), 8);
    return;
  }
  if (t->isPointerTy()) {
    (void)bits(t);
    auto [v, k] = address(c, dl);
    s.relocations.push_back({at, symbolName(*v), Relocation::Absolute64, k});
    return;
  }
  if (auto *a = dyn_cast<ArrayType>(t)) {
    const auto step = allocSize(dl, a->getElementType());
    for (unsigned i = 0; i < a->getNumElements(); ++i) {
      auto *elem = c->getAggregateElement(i);
      if (!elem)
        reject("unsupported array initializer");
      flatten(elem, a->getElementType(), dl, s, at + std::size_t(step) * i);
    }
    return;
  }
  if (auto *st = dyn_cast<StructType>(t)) {
    const auto *sl = dl.getStructLayout(st);
    for (unsigned i = 0; i < st->getNumElements(); ++i) {
      auto *elem = c->getAggregateElement(i);
      if (!elem)
        reject("unsupported struct initializer");
      flatten(elem, st->getElementType(i), dl, s, at + sl->getElementOffset(i));
    }
    return;
  }
  reject("unsupported global initializer");
}
void global(const GlobalVariable &g, const DataLayout &dl, Program &p) {
  checkLinkage(g);
  emitGlobal(g, dl, p, symbolName, flatten);
}
// The final expansion stage only consumes immutable, verified plans. The
// allocator, block placement, stack allocation and SysV classification have
// all completed before a single instruction is written to a section.
class FunctionEmitter {
  const MachineFunction &machine;
  const Allocation &allocation;
  const FrameLayout &frame;
  const Function &f;
  const DataLayout &dl;
  Program &p;
  X86 &x;
  const bool optimize;
  const std::string prefix;
  unsigned unique = 0;
  const Value *cached = nullptr;

  int slot(const Value *v) const { return frame.offset(machine.ids.at(v)); }
  std::string label(const BasicBlock *bb) const {
    return prefix + "b" + std::to_string(machine.blockID.at(bb));
  }
  std::string temporary() { return prefix + "e" + std::to_string(unique++); }
  void zeroExtend(Reg r, unsigned n) {
    if (n == 32)
      x.zero32(r);
    else if (n < 32)
      x.literalOp("and", 4, r, (1u << n) - 1, 4);
  }
  void signExtend(Reg r, unsigned n) {
    if (n == 64)
      return;
    if (n == 1) {
      zeroExtend(r, n);
      x.shiftImmediate(4, r, 8, 63, "shl");
      x.shiftImmediate(7, r, 8, 63, "sar");
    } else
      x.signExtend(r, r, n / 8);
  }
  void value(const Value *v, Reg r) {
    if (auto *c = dyn_cast<ConstantInt>(v)) {
      (void)bits(c->getType());
      x.imm(r, c->getZExtValue());
      return;
    }
    if (auto *c = dyn_cast<ConstantFP>(v)) {
      (void)bits(c->getType());
      x.imm(r, c->getValueAPF().bitcastToAPInt().getZExtValue());
      return;
    }
    if (isa<ConstantPointerNull>(v)) {
      x.imm(r, 0);
      return;
    }
    if (isa<GlobalValue>(v) || isa<ConstantExpr>(v)) {
      auto [s, off] = address(cast<Constant>(v), dl);
      x.leaSymbol(r, symbolName(*s));
      if (off < INT32_MIN || off > INT32_MAX)
        reject("static address addend exceeds signed 32 bits");
      x.literalOp("add", 0, r, static_cast<int>(off));
      return;
    }
    if (isa<AllocaInst>(v)) {
      // Rematerialize the address, never the contents of a GC root.
      x.lea(r, BP, slot(v));
      return;
    }
    if (v == cached) {
      x.move(r, R11);
      return;
    }
    const auto it = machine.ids.find(v);
    if (it == machine.ids.end())
      reject("unsupported value or constant");
    if (auto reg = allocation.homes[it->second].reg)
      x.move(r, *reg);
    else
      x.load(r, BP, slot(v));
  }
  unsigned words(Type *type) const {
    const auto tc = abi::classify(type, dl);
    if (tc.memory() || !type->isStructTy())
      reject("unsupported aggregate shape");
    return tc.count;
  }
  void aggregateWord(const Value *v, unsigned word, Reg out) {
    if (auto *c = dyn_cast<Constant>(v)) {
      if (isa<PoisonValue>(c) || isa<UndefValue>(c)) {
        x.imm(out, 0);
        return; // Only used as an insertvalue base.
      }
      auto *part = c->getAggregateElement(word);
      if (!part)
        reject("unsupported aggregate constant");
      value(part, out);
      return;
    }
    x.load(out, BP, slot(v) + int(word * 8));
  }
  void finish(const Value *v, Reg r = AX) {
    zeroExtend(r, bits(v->getType()));
    const auto id = machine.ids.at(v);
    if (auto reg = allocation.homes[id].reg)
      x.move(*reg, r);
    else if (allocation.deferred[id])
      x.move(R10, r);
    else {
      x.store(BP, slot(v), r);
      if (cached == v)
        x.move(R11, r);
    }
  }
  void phis(const BasicBlock *from, const BasicBlock *to) {
    const auto &copies = machine.edge(from, to).parallel;
    // All reads precede *any* write. This also works for arbitrary cycles,
    // self-loops and collapsed switch edges, not just scalar swaps.
    for (unsigned i = 0; i < copies.size(); ++i) {
      const auto &c = copies[i];
      auto *v = machine.values.at(c.dest).source;
      const bool save = copies.size() > 1;
      if (v->getType()->isStructTy()) {
        for (unsigned j = 0; j < words(v->getType()); ++j) {
          aggregateWord(c.incoming, j, AX);
          x.store(BP,
                  (save ? frame.parallelScratch.at(i) : slot(v)) + int(j * 8),
                  AX);
        }
      } else {
        value(c.incoming, AX);
        if (save)
          x.store(BP, frame.parallelScratch.at(i), AX);
        else
          finish(v);
      }
    }
    if (copies.size() < 2)
      return;
    for (unsigned i = 0; i < copies.size(); ++i) {
      auto *v = machine.values.at(copies[i].dest).source;
      if (v->getType()->isStructTy()) {
        for (unsigned j = 0; j < words(v->getType()); ++j) {
          x.load(AX, BP, frame.parallelScratch.at(i) + int(j * 8));
          x.store(BP, slot(v) + int(j * 8), AX);
        }
      } else {
        x.load(AX, BP, frame.parallelScratch.at(i));
        finish(v);
      }
    }
  }
  void branch(const BranchInst &b, const BasicBlock *next) {
    if (b.isUnconditional()) {
      const auto *target = b.getSuccessor(0);
      phis(b.getParent(), target);
      if (target != next)
        x.jump(label(target));
      return;
    }
    auto *t = b.getSuccessor(0), *n = b.getSuccessor(1);
    if (t == n) {
      phis(b.getParent(), t);
      if (t != next)
        x.jump(label(t));
      return;
    }
    value(b.getCondition(), AX);
    x.binary("test", 0x85, AX, AX, 4);
    // Keep PHI transfers edge-local even after block placement.
    if (t->phis().empty() && n->phis().empty()) {
      if (t == next) {
        x.jump(label(n), 4);
        return;
      }
      x.jump(label(t), 5);
      if (n != next)
        x.jump(label(n));
      return;
    }
    const auto fallCopy = temporary();
    const bool trueFalls = t == next;
    x.jump(fallCopy, trueFalls ? 5 : 4);
    auto *fall = trueFalls ? t : n;
    auto *other = trueFalls ? n : t;
    phis(b.getParent(), other);
    x.jump(label(other));
    x.label(fallCopy);
    phis(b.getParent(), fall);
    if (fall != next)
      x.jump(label(fall));
  }
  void floatBinary(const BinaryOperator &b) {
    value(b.getOperand(0), AX);
    value(b.getOperand(1), CX);
    x.toXmm(0, AX);
    x.toXmm(1, CX);
    switch (b.getOpcode()) {
    case Instruction::FAdd:
      x.floatOp("addsd", 0x58, 0, 1);
      break;
    case Instruction::FSub:
      x.floatOp("subsd", 0x5c, 0, 1);
      break;
    case Instruction::FMul:
      x.floatOp("mulsd", 0x59, 0, 1);
      break;
    case Instruction::FDiv:
      x.floatOp("divsd", 0x5e, 0, 1);
      break;
    default:
      reject("unsupported double arithmetic");
    }
    x.fromXmm(AX, 0);
    finish(&b);
  }
  void integerBinary(const BinaryOperator &b) {
    const unsigned n = bits(b.getType()), w = std::max(4u, width(b.getType()));
    value(b.getOperand(0), AX);
    const auto opcode = b.getOpcode();
    if (optimize &&
        (opcode == Instruction::Mul || opcode == Instruction::UDiv ||
         opcode == Instruction::SDiv)) {
      if (const auto *c = dyn_cast<ConstantInt>(b.getOperand(1));
          c && c->getValue().isPowerOf2() &&
          (opcode != Instruction::SDiv || !c->isNegative())) {
        const auto k = c->getValue().logBase2();
        if (opcode == Instruction::SDiv && k) {
          // Correct rounding for negative values: add (2^k - 1) before SAR.
          signExtend(AX, n);
          x.move(CX, AX, w);
          x.shiftImmediate(7, CX, w, w * 8 - 1, "sar");
          x.shiftImmediate(5, CX, w, w * 8 - k, "shr");
          x.binary("add", 0x01, AX, CX, w);
        }
        x.shiftImmediate(opcode == Instruction::Mul    ? 4
                         : opcode == Instruction::UDiv ? 5
                                                       : 7,
                         AX, w, k,
                         opcode == Instruction::Mul    ? "shl"
                         : opcode == Instruction::UDiv ? "shr"
                                                       : "sar");
        finish(&b);
        return;
      }
    }
    value(b.getOperand(1), CX);
    switch (b.getOpcode()) {
    case Instruction::Add:
      x.binary("add", 0x01, AX, CX, w);
      break;
    case Instruction::Sub:
      x.binary("sub", 0x29, AX, CX, w);
      break;
    case Instruction::Mul:
      x.multiply(AX, CX, w);
      break;
    case Instruction::And:
      x.binary("and", 0x21, AX, CX, w);
      break;
    case Instruction::Or:
      x.binary("or", 0x09, AX, CX, w);
      break;
    case Instruction::Xor:
      x.binary("xor", 0x31, AX, CX, w);
      break;
    case Instruction::Shl:
      x.shift(4, AX, w, "shl");
      break;
    case Instruction::LShr:
      x.shift(5, AX, w, "shr");
      break;
    case Instruction::AShr:
      signExtend(AX, n);
      x.shift(7, AX, w, "sar");
      break;
    case Instruction::UDiv:
    case Instruction::URem:
    case Instruction::SDiv:
    case Instruction::SRem: {
      const bool sign = b.getOpcode() == Instruction::SDiv ||
                        b.getOpcode() == Instruction::SRem;
      if (sign) {
        signExtend(AX, n);
        signExtend(CX, n);
        x.signedDividend(w);
      } else
        x.binary("xor", 0x31, DX, DX, 4);
      x.divide(CX, w, sign);
      if (b.getOpcode() == Instruction::URem ||
          b.getOpcode() == Instruction::SRem)
        x.move(AX, DX, w);
      break;
    }
    default:
      reject("unsupported integer opcode");
    }
    finish(&b);
  }
  void compare(const ICmpInst &i) {
    value(i.getOperand(0), AX);
    value(i.getOperand(1), CX);
    const auto n = bits(i.getOperand(0)->getType());
    if (i.isSigned()) {
      signExtend(AX, n);
      signExtend(CX, n);
    }
    x.binary("cmp", 0x39, AX, CX, 8);
    const unsigned cc[] = {4, 5, 7, 3, 2, 6, 15, 13, 12, 14};
    x.set(cc[unsigned(i.getPredicate()) - unsigned(CmpInst::ICMP_EQ)], AX);
    finish(&i);
  }
  void fcompare(const FCmpInst &i) {
    value(i.getOperand(0), AX);
    value(i.getOperand(1), CX);
    if (!i.getOperand(0)->getType()->isDoubleTy())
      reject("only double fcmp is supported");
    x.toXmm(0, AX);
    x.toXmm(1, CX);
    x.fcompare(0, 1);
    switch (i.getPredicate()) {
    case CmpInst::FCMP_FALSE:
      x.imm(AX, 0);
      break;
    case CmpInst::FCMP_TRUE:
      x.imm(AX, 1);
      break;
    case CmpInst::FCMP_ORD:
      x.set(11, AX);
      break;
    case CmpInst::FCMP_UNO:
      x.set(10, AX);
      break;
    case CmpInst::FCMP_OGT:
      x.set(7, AX);
      break;
    case CmpInst::FCMP_OGE:
      x.set(3, AX);
      break;
    case CmpInst::FCMP_ONE:
      x.set(5, AX);
      break;
    case CmpInst::FCMP_UEQ:
      x.set(4, AX);
      break;
    case CmpInst::FCMP_ULT:
      x.set(2, AX);
      break;
    case CmpInst::FCMP_ULE:
      x.set(6, AX);
      break;
    default: {
      const auto pr = i.getPredicate();
      const bool ord = pr == CmpInst::FCMP_OEQ || pr == CmpInst::FCMP_OLT ||
                       pr == CmpInst::FCMP_OLE;
      const unsigned cc = pr == CmpInst::FCMP_OEQ   ? 4
                          : pr == CmpInst::FCMP_OLT ? 2
                          : pr == CmpInst::FCMP_OLE ? 6
                          : pr == CmpInst::FCMP_UGT ? 7
                          : pr == CmpInst::FCMP_UGE ? 3
                                                    : 5;
      x.set(cc, AX);
      x.set(ord ? 11 : 10, CX);
      x.binary(ord ? "and" : "or", ord ? 0x21 : 0x09, AX, CX, 4);
    }
    }
    finish(&i);
  }
  bool intrinsic(const CallBase &cb) {
    auto *target = cb.getCalledFunction();
    if (!target || !target->isIntrinsic())
      return false;
    switch (target->getIntrinsicID()) {
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_assign:
      return true;
    case Intrinsic::trap:
      x.trap();
      return true;
    case Intrinsic::expect:
    case Intrinsic::expect_with_probability:
      value(cb.getArgOperand(0), AX);
      finish(&cb);
      return true;
    case Intrinsic::sadd_with_overflow:
    case Intrinsic::ssub_with_overflow:
    case Intrinsic::smul_with_overflow:
    case Intrinsic::uadd_with_overflow:
    case Intrinsic::usub_with_overflow:
    case Intrinsic::umul_with_overflow: {
      const auto id = target->getIntrinsicID();
      const auto n = bits(cb.getArgOperand(0)->getType());
      const auto w = n / 8;
      const bool multiply = id == Intrinsic::smul_with_overflow ||
                            id == Intrinsic::umul_with_overflow;
      const bool add = id == Intrinsic::sadd_with_overflow ||
                       id == Intrinsic::uadd_with_overflow;
      const bool sign = id == Intrinsic::sadd_with_overflow ||
                        id == Intrinsic::ssub_with_overflow ||
                        id == Intrinsic::smul_with_overflow;
      value(cb.getArgOperand(0), AX);
      value(cb.getArgOperand(1), CX);
      if (n < 16) {
        // x86 has no two-address byte imul, and i1 is narrower than the
        // FLAGS width. Compute exactly in 32 bits, then test truncation.
        if (sign) {
          signExtend(AX, n);
          signExtend(CX, n);
        }
        if (multiply)
          x.multiply(AX, CX, 4);
        else
          x.binary(add ? "add" : "sub", add ? 0x01 : 0x29, AX, CX, 4);
        x.move(DX, AX, 4);
        if (sign)
          signExtend(DX, n);
        else
          zeroExtend(DX, n);
        x.binary("cmp", 0x39, AX, DX, 4);
        x.set(5, CX);
      } else {
        if (multiply) {
          if (sign)
            x.multiply(AX, CX, w);
          else
            x.unsignedMultiply(CX, w);
        } else
          x.binary(add ? "add" : "sub", add ? 0x01 : 0x29, AX, CX, w);
        x.set(sign ? 0 : 2, CX);
      }
      zeroExtend(AX, n);
      x.store(BP, slot(&cb), AX);
      x.store(BP, slot(&cb) + 8, CX);
      return true;
    }
    case Intrinsic::memset:
    case Intrinsic::memcpy:
    case Intrinsic::memmove: {
      auto *mi = dyn_cast<MemIntrinsic>(&cb);
      if (!mi || mi->isVolatile())
        reject("volatile memory intrinsic unsupported");
      value(cb.getArgOperand(0), DI);
      value(cb.getArgOperand(1), SI);
      value(cb.getArgOperand(2), DX);
      const auto id = target->getIntrinsicID();
      x.call(id == Intrinsic::memset   ? "memset"
             : id == Intrinsic::memcpy ? "memcpy"
                                       : "memmove");
      return true;
    }
    default:
      reject("unsupported intrinsic " + target->getName().str());
    }
  }
  // Linux x86-64 stack pages grow downwards. Do not leap over pages when
  // reserving a large static frame or outgoing argument area. These two
  // expansion points precede all ABI copies: AX and R10 are scratch and
  // the writes touch only newly reserved space. No hidden calls or GC.
  void reserveStack(unsigned bytes) {
    constexpr unsigned page = 4096;
    if (bytes < page) {
      x.literalOp("sub", 5, SP, int(bytes));
      return;
    }
    const auto loop = temporary();
    x.imm(AX, 0);
    x.imm(R10, bytes / page);
    x.label(loop);
    x.literalOp("sub", 5, SP, page);
    x.store(SP, 0, AX, 1);
    x.literalOp("sub", 5, R10, 1);
    x.jump(loop, 5);
    if (bytes % page) {
      x.literalOp("sub", 5, SP, int(bytes % page));
      x.store(SP, 0, AX, 1);
    }
  }
  void copyByVal(const Value *address, const abi::ArgLocation &arg) {
    // Emit no hidden libc calls or GC safepoints. Loop for large objects;
    // explicitly transfer the tail without reading past the source object.
    value(address, SI);
    x.lea(DI, SP, int(arg.stackOffset));
    auto left = arg.byvalBytes;
    if (left >= 64) {
      const auto loop = temporary();
      x.imm(CX, left / 8);
      x.label(loop);
      x.load(AX, SI, 0);
      x.store(DI, 0, AX);
      x.literalOp("add", 0, SI, 8);
      x.literalOp("add", 0, DI, 8);
      x.literalOp("sub", 5, CX, 1);
      x.jump(loop, 5);
      left %= 8;
    }
    int offset = 0;
    for (auto width : {8u, 4u, 2u, 1u}) {
      while (left >= width) {
        x.load(AX, SI, offset, width);
        x.store(DI, offset, AX, width);
        offset += int(width);
        left -= width;
      }
    }
  }
  void call(const CallInst &c) {
    const auto &layout = machine.calls.at(&c);
    const int space = int(alignedOffset(layout.stackBytes, 16));
    reserveStack(unsigned(space));
    // Perform copies first: SI, DI and CX are still scratch, not live
    // outgoing argument registers. The allocator excludes them at calls.
    for (unsigned i = 0; i < layout.args.size(); ++i)
      if (layout.args[i].byvalBytes)
        copyByVal(c.getArgOperand(i), layout.args[i]);
    for (unsigned i = 0; i < layout.args.size(); ++i) {
      const auto &arg = layout.args[i];
      auto *v = c.getArgOperand(i);
      for (unsigned j = 0; j < arg.regCount; ++j) {
        const auto &part = arg.regs[j];
        const auto dest = part.onStack || part.kind == abi::Eightbyte::Sse
                              ? AX
                              : intArgs.at(part.index);
        if (v->getType()->isStructTy())
          aggregateWord(v, part.word, dest);
        else {
          value(v, dest);
          if (c.paramHasAttr(i, Attribute::SExt))
            signExtend(dest, bits(v->getType()));
        }
        if (part.onStack)
          x.store(SP, int(part.index), dest);
        else if (part.kind == abi::Eightbyte::Sse)
          x.toXmm(part.index, dest);
      }
    }
    if (auto *fn = c.getCalledFunction())
      x.call(symbolName(*fn));
    else {
      value(c.getCalledOperand(), R11);
      x.call(R11);
    }
    x.literalOp("add", 0, SP, space);
    if (c.getType()->isVoidTy())
      return;
    if (!c.getType()->isStructTy()) {
      if (c.getType()->isDoubleTy())
        x.fromXmm(AX, 0);
      finish(&c);
      return;
    }
    const auto ret = abi::classify(c.getType(), dl);
    unsigned gp = 0, fp = 0;
    for (unsigned j = 0; j < ret.count; ++j) {
      Reg src = CX;
      if (ret.words[j] == abi::Eightbyte::Sse)
        x.fromXmm(CX, fp++);
      else
        src = intResult.at(gp++);
      x.store(BP, slot(&c) + int(j * 8), src);
    }
  }
  void returnValue(const ReturnInst &r, const BasicBlock *next) {
    if (machine.sret)
      value(machine.sret, AX);
    if (auto *v = r.getReturnValue()) {
      if (v->getType()->isStructTy()) {
        const auto ret = abi::classify(v->getType(), dl);
        unsigned gp = 0, fp = 0;
        for (unsigned j = 0; j < ret.count; ++j) {
          if (ret.words[j] == abi::Eightbyte::Sse) {
            aggregateWord(v, j, CX);
            x.toXmm(fp++, CX);
          } else
            aggregateWord(v, j, intResult.at(gp++));
        }
      } else {
        value(v, AX);
        if (v->getType()->isDoubleTy())
          x.toXmm(0, AX);
        else if (f.hasRetAttribute(Attribute::SExt))
          signExtend(AX, bits(v->getType()));
      }
    }
    if (frame.sharedReturn) {
      if (next)
        x.jump(prefix + "ret");
    } else
      epilogue();
  }
  void gep(const GetElementPtrInst &g) {
    MapVector<Value *, APInt> vars;
    APInt offset(64, 0);
    if (g.getPointerAddressSpace() != 0 ||
        !g.collectOffset(dl, 64, vars, offset))
      reject("unsupported GEP offset");
    value(g.getPointerOperand(), AX);
    if (!offset.isZero()) {
      x.imm(CX, offset.getZExtValue());
      x.binary("add", 0x01, AX, CX, 8);
    }
    for (const auto &[operand, multiplier] : vars) {
      value(operand, CX);
      signExtend(CX, bits(operand->getType()));
      if (!multiplier.isOne()) {
        x.imm(DX, multiplier.getZExtValue());
        x.multiply(CX, DX, 8);
      }
      x.binary("add", 0x01, AX, CX, 8);
    }
    finish(&g);
  }
  void epilogue() {
    for (auto [reg, off] : frame.saved)
      x.load(reg, BP, off);
    if (frame.hasFrame) {
      x.move(SP, BP);
      x.pop(BP);
    }
    x.ret();
  }
  void instruction(const MachineOp &op, const BasicBlock *next) {
    const auto &i = *op.source;
    switch (op.opcode) {
    case OpCode::Phi:
    case OpCode::FrameAddr:
      return;
    case OpCode::IntALU:
      integerBinary(cast<BinaryOperator>(i));
      return;
    case OpCode::SseALU:
      floatBinary(cast<BinaryOperator>(i));
      return;
    case OpCode::Return:
      returnValue(cast<ReturnInst>(i), next);
      return;
    case OpCode::Branch:
      branch(cast<BranchInst>(i), next);
      return;
    case OpCode::Switch: {
      auto *s = cast<SwitchInst>(&i);
      value(s->getCondition(), R10);
      std::vector<std::pair<std::string, const BasicBlock *>> thunks;
      for (const auto &c : s->cases()) {
        const auto dest = temporary();
        value(c.getCaseValue(), CX);
        x.binary("cmp", 0x39, R10, CX, 8);
        x.jump(dest, 4);
        thunks.emplace_back(dest, c.getCaseSuccessor());
      }
      phis(s->getParent(), s->getDefaultDest());
      x.jump(label(s->getDefaultDest()));
      for (const auto &[l, t] : thunks) {
        x.label(l);
        phis(s->getParent(), t);
        x.jump(label(t));
      }
      return;
    }
    case OpCode::Compare:
      compare(cast<ICmpInst>(i));
      return;
    case OpCode::FCompare:
      fcompare(cast<FCmpInst>(i));
      return;
    case OpCode::Call:
      call(cast<CallInst>(i));
      return;
    case OpCode::Intrinsic:
      if (!intrinsic(cast<CallInst>(i)))
        reject("unhandled intrinsic");
      return;
    case OpCode::Address:
      gep(cast<GetElementPtrInst>(i));
      return;
    case OpCode::Load: {
      const auto *l = cast<LoadInst>(&i);
      if (l->isAtomic() || l->isVolatile())
        reject("atomic/volatile load unsupported");
      value(l->getPointerOperand(), CX);
      if (l->getType()->isStructTy()) {
        for (unsigned j = 0; j < words(l->getType()); ++j) {
          x.load(AX, CX, int(j * 8));
          x.store(BP, slot(l) + int(j * 8), AX);
        }
      } else {
        x.load(AX, CX, 0, width(l->getType()));
        finish(l);
      }
      return;
    }
    case OpCode::Store: {
      const auto *s = cast<StoreInst>(&i);
      if (s->isAtomic() || s->isVolatile())
        reject("atomic/volatile store unsupported");
      value(s->getPointerOperand(), CX);
      const auto *v = s->getValueOperand();
      if (v->getType()->isStructTy()) {
        for (unsigned j = 0; j < words(v->getType()); ++j) {
          aggregateWord(v, j, AX);
          x.store(CX, int(j * 8), AX);
        }
      } else {
        value(v, AX);
        x.store(CX, 0, AX, width(v->getType()));
      }
      return;
    }
    case OpCode::Extract: {
      const auto *e = cast<ExtractValueInst>(&i);
      if (e->getNumIndices() != 1 || *e->idx_begin() > 1)
        reject("unsupported aggregate extraction index");
      const auto *aggregate = e->getAggregateOperand();
      const auto j = *e->idx_begin();
      if (!abi::classify(aggregate->getType(), dl).memory())
        aggregateWord(aggregate, j, AX);
      else {
        if (!isa<IntrinsicInst>(aggregate))
          reject("unsupported aggregate extraction");
        x.load(AX, BP, slot(aggregate) + 8 * int(j));
      }
      finish(e);
      return;
    }
    case OpCode::Insert: {
      const auto *e = cast<InsertValueInst>(&i);
      if (e->getNumIndices() != 1 || *e->idx_begin() > 1)
        reject("unsupported aggregate insertion");
      for (unsigned j = 0; j < words(e->getType()); ++j) {
        if (*e->idx_begin() == j)
          value(e->getInsertedValueOperand(), AX);
        else
          aggregateWord(e->getAggregateOperand(), j, AX);
        x.store(BP, slot(e) + int(8 * j), AX);
      }
      return;
    }
    case OpCode::Select: {
      const auto *s = cast<SelectInst>(&i);
      const auto falseLabel = temporary(), end = temporary();
      value(s->getCondition(), AX);
      x.binary("test", 0x85, AX, AX, 4);
      x.jump(falseLabel, 4);
      if (s->getType()->isStructTy()) {
        const auto materialize = [&](const Value *v) {
          for (unsigned j = 0; j < words(v->getType()); ++j) {
            aggregateWord(v, j, AX);
            x.store(BP, slot(s) + int(j * 8), AX);
          }
        };
        materialize(s->getTrueValue());
        x.jump(end);
        x.label(falseLabel);
        materialize(s->getFalseValue());
        x.label(end);
      } else {
        value(s->getTrueValue(), AX);
        x.jump(end);
        x.label(falseLabel);
        value(s->getFalseValue(), AX);
        x.label(end);
        finish(s);
      }
      return;
    }
    case OpCode::Convert: {
      const auto *c = cast<CastInst>(&i);
      auto *v = c->getOperand(0);
      if (c->getOpcode() == Instruction::BitCast && bits(c->getType()) == 64 &&
          bits(v->getType()) == 64) {
        const auto from = machine.ids.find(v);
        if (from != machine.ids.end() && allocation.homes[op.def].reg &&
            allocation.homes[op.def].reg == allocation.homes[from->second].reg)
          return;
      }
      value(v, AX);
      switch (c->getOpcode()) {
      case Instruction::SExt:
        signExtend(AX, bits(v->getType()));
        break;
      case Instruction::ZExt:
      case Instruction::Trunc:
      case Instruction::BitCast:
      case Instruction::PtrToInt:
      case Instruction::IntToPtr:
        break;
      case Instruction::SIToFP:
        signExtend(AX, bits(v->getType()));
        x.intToDouble(0, AX);
        x.fromXmm(AX, 0);
        break;
      case Instruction::UIToFP: {
        if (bits(v->getType()) < 64) {
          x.intToDouble(0, AX);
        } else {
          // For high-bit values use a sticky low bit before doubling,
          // avoiding a second rounding on the discarded remainder.
          const auto positive = temporary(), done = temporary();
          x.binary("test", 0x85, AX, AX, 8);
          x.jump(positive, 9);
          x.move(CX, AX);
          x.literalOp("and", 4, CX, 1, 4);
          x.shiftImmediate(5, AX, 8, 1, "shr");
          x.binary("or", 0x09, AX, CX, 8);
          x.intToDouble(0, AX);
          x.floatOp("addsd", 0x58, 0, 0);
          x.jump(done);
          x.label(positive);
          x.intToDouble(0, AX);
          x.label(done);
        }
        x.fromXmm(AX, 0);
        break;
      }
      case Instruction::FPToSI:
        if (!v->getType()->isDoubleTy())
          reject("only double-to-integer conversion is supported");
        x.toXmm(0, AX);
        x.doubleToInt(AX, 0);
        break;
      case Instruction::FPToUI: {
        if (!v->getType()->isDoubleTy())
          reject("only double-to-integer conversion is supported");
        x.toXmm(0, AX);
        if (bits(c->getType()) < 64)
          x.doubleToInt(AX, 0);
        else {
          const auto low = temporary(), done = temporary();
          x.imm(CX, UINT64_C(0x43e0000000000000)); // 2^63
          x.toXmm(1, CX);
          x.fcompare(0, 1);
          x.jump(low, 2);
          x.floatOp("subsd", 0x5c, 0, 1);
          x.doubleToInt(AX, 0);
          x.imm(CX, UINT64_C(1) << 63);
          x.binary("or", 0x09, AX, CX, 8);
          x.jump(done);
          x.label(low);
          x.doubleToInt(AX, 0);
          x.label(done);
        }
        break;
      }
      default:
        reject("unsupported cast");
      }
      finish(c);
      return;
    }
    case OpCode::FNeg: {
      value(i.getOperand(0), AX);
      x.imm(CX, UINT64_C(1) << 63);
      x.binary("xor", 0x31, AX, CX, 8);
      finish(&i);
      return;
    }
    case OpCode::Trap:
      x.trap();
      return;
    }
    reject("invalid selected instruction");
  }

public:
  FunctionEmitter(const MachineFunction &mf, const Allocation &homes,
                  const FrameLayout &stack, Program &program, X86 &encoder,
                  unsigned id)
      : machine(mf), allocation(homes), frame(stack), f(mf.source), dl(mf.dl),
        p(program), x(encoder), optimize(mf.level >= 2),
        prefix(".L__nova_native_" + std::to_string(id) + "_") {}
  void run() {
    const auto n = symbolName(f);
    p.assembly << "\t.text\n";
    x.align(std::max<std::uint64_t>(16, f.getAlign().valueOrOne().value()));
    const auto begin = x.size();
    p.assembly << (f.hasLocalLinkage() ? "\t.local " : "\t.globl ")
               << asmSymbol(n) << "\n\t.type " << asmSymbol(n)
               << ", @function\n"
               << asmSymbol(n) << ":\n";
    if (frame.hasFrame) {
      x.push(BP);
      x.move(BP, SP);
      reserveStack(unsigned(frame.bytes));
    }
    for (auto [reg, off] : frame.saved)
      x.store(BP, off, reg);
    for (const auto &a : f.args()) {
      const auto &arg = machine.parameters.args.at(a.getArgNo());
      if (arg.byvalBytes) {
        x.lea(AX, BP, 16 + int(arg.stackOffset));
        finish(&a);
        continue;
      }
      for (unsigned i = 0; i < arg.regCount; ++i) {
        const auto &part = arg.regs[i];
        if (!part.onStack && part.kind == abi::Eightbyte::Integer &&
            allocation.homes[machine.ids.at(&a)].reg ==
                intArgs.at(part.index) &&
            bits(a.getType()) == 64)
          continue;
        if (part.onStack)
          x.load(AX, BP, 16 + int(part.index));
        else if (part.kind == abi::Eightbyte::Sse)
          x.fromXmm(AX, part.index);
        else
          x.move(AX, intArgs.at(part.index));
        if (a.getType()->isStructTy())
          x.store(BP, slot(&a) + int(8 * part.word), AX);
        else
          finish(&a);
      }
    }
    for (std::size_t j = 0; j < machine.order.size(); ++j) {
      const auto index = machine.order[j];
      const auto &b = machine.blocks[index];
      const auto *next = j + 1 < machine.order.size()
                             ? machine.blocks[machine.order[j + 1]].source
                             : nullptr;
      if (j && b.hotHeader)
        x.align(16);
      x.label(label(b.source));
      if (auto it = allocation.coldIncoming.find(index);
          it != allocation.coldIncoming.end())
        x.store(BP, frame.offset(it->second), R10);
      const auto &slices = allocation.localSlices[index];
      auto slice = slices.begin();
      for (const auto &op : b.ops) {
        if (slice != slices.end() && op.read > slice->end)
          ++slice;
        cached = nullptr;
        if (slice != slices.end() && slice->begin <= op.write()) {
          cached = machine.values[slice->value].source;
          if (slice->begin == op.read && slice->reload)
            x.load(R11, BP, frame.offset(slice->value));
        }
        try {
          instruction(op, next);
        } catch (const std::runtime_error &e) {
          std::string ir;
          llvm::raw_string_ostream line(ir);
          op.source->print(line);
          reject(e.what() + std::string("\n    ") + line.str());
        }
      }
    }
    if (frame.sharedReturn) {
      x.label(prefix + "ret");
      epilogue();
    }
    p.symbols.push_back(
        {n, Segment::Text, begin, x.size() - begin, f.hasLocalLinkage(), 2});
    p.assembly << "\t.size " << asmSymbol(n) << ", .-" << asmSymbol(n) << '\n';
  }
};
} // namespace

llvm::Error emit(const llvm::Module &module, llvm::raw_pwrite_stream &out,
                 const CodeGenOptions &options) {
  try {
    if (options.native_loop_weight > 1024 ||
        options.native_frequency_weight > 1024)
      reject("native weights must be in 0..1024");
    if (options.reloc_model != RelocModel::Static || options.cpu != "generic" ||
        !options.features.empty())
      reject("only the generic static x86-64 profile is implemented");
    if (!module.alias_empty() || !module.ifunc_empty() ||
        !module.getModuleInlineAsm().empty())
      reject("aliases, ifuncs and module inline asm are not supported");
    Program p(options.output_kind == OutputKind::Assembly);
    const auto level = unsigned(options.opt_level);
    if (level > 3)
      reject("unsupported native optimization level");
    X86 encoder(p, level > 0, level >= 3, level >= 2);
    for (const auto &g : module.globals())
      global(g, module.getDataLayout(), p);
    unsigned functionId = 0;
    for (const auto &f : module) {
      if (f.isDeclaration()) {
        if (!f.isIntrinsic())
          checkLinkage(f);
        continue;
      }
      try {
        checkLinkage(f);
        const MachineFunction machine(f, module.getDataLayout(), options);
        const Allocation allocation(machine, options.native_trace);
        const FrameLayout frame(machine, allocation, options.native_trace);
        FunctionEmitter(machine, allocation, frame, p, encoder, functionId++)
            .run();
      } catch (const std::exception &e) {
        reject("function " + f.getName().str() + ": " + e.what());
      }
    }
    encoder.resolve();
    if (options.output_kind == OutputKind::Object) {
      const auto bytes = emitElf(p);
      out.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    } else {
      p.assembly << "\t.section .note.GNU-stack,\"\",@progbits\n";
      out << p.assembly.str();
    }
    out.flush();
    return llvm::Error::success();
  } catch (const std::exception &e) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "native backend: %s", e.what());
  }
}
} // namespace nova::backend::native
