#include "MachineIR.h"

#include "llvm/Analysis/BlockFrequencyInfo.h"
#include "llvm/Analysis/BranchProbabilityInfo.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <unordered_set>

namespace nova::backend::native {
using namespace llvm;
namespace {
[[noreturn]] void fail(const std::string &what) {
  throw std::runtime_error(what);
}

void checkAttributes(AttributeList attrs, FunctionType *type) {
  for (unsigned i = 0; i < type->getNumParams(); ++i) {
    for (auto a :
         {Attribute::InAlloca, Attribute::Preallocated, Attribute::ByRef,
          Attribute::InReg, Attribute::Nest, Attribute::SwiftSelf,
          Attribute::SwiftError, Attribute::SwiftAsync})
      if (attrs.hasParamAttr(i, a))
        fail("unsupported calling-convention parameter attribute");
    if (attrs.hasParamAttr(i, Attribute::StructRet) &&
        (i != 0 || !type->getReturnType()->isVoidTy() ||
         !type->getParamType(i)->isPointerTy()))
      fail("sret requires the first pointer argument and a void result");
  }
  if (attrs.hasRetAttr(Attribute::InReg))
    fail("unsupported calling-convention return attribute");
}

bool isOverflowPair(const Value &v) {
  const auto *i = dyn_cast<IntrinsicInst>(&v);
  if (!i)
    return false;
  switch (i->getIntrinsicID()) {
  case Intrinsic::sadd_with_overflow:
  case Intrinsic::ssub_with_overflow:
  case Intrinsic::smul_with_overflow:
  case Intrinsic::uadd_with_overflow:
  case Intrinsic::usub_with_overflow:
  case Intrinsic::umul_with_overflow:
    return true;
  default:
    return false;
  }
}

OpCode select(const Instruction &i) {
  if (isa<BinaryOperator>(i))
    return i.getType()->isDoubleTy() ? OpCode::SseALU : OpCode::IntALU;
  if (isa<CastInst>(i))
    return OpCode::Convert;
  switch (i.getOpcode()) {
  case Instruction::PHI:
    return OpCode::Phi;
  case Instruction::Alloca:
    return OpCode::FrameAddr;
  case Instruction::FNeg:
    return OpCode::FNeg;
  case Instruction::ICmp:
    return OpCode::Compare;
  case Instruction::FCmp:
    return OpCode::FCompare;
  case Instruction::Ret:
    return OpCode::Return;
  case Instruction::Br:
    return OpCode::Branch;
  case Instruction::Switch:
    return OpCode::Switch;
  case Instruction::Call:
    return isa<IntrinsicInst>(i) ? OpCode::Intrinsic : OpCode::Call;
  case Instruction::GetElementPtr:
    return OpCode::Address;
  case Instruction::Load:
    return OpCode::Load;
  case Instruction::Store:
    return OpCode::Store;
  case Instruction::ExtractValue:
    return OpCode::Extract;
  case Instruction::InsertValue:
    return OpCode::Insert;
  case Instruction::Select:
    return OpCode::Select;
  case Instruction::Unreachable:
    return OpCode::Trap;
  default:
    fail("unsupported instruction " + std::string(i.getOpcodeName()));
  }
}

void lowerEffects(MachineFunction &mf, MachineOp &op) {
  // AX, CX, DX and XMM0/1 are fixed scratch registers for expansion.
  // This is a conservative may-def mask, not a claim that every bit is
  // written on every path. Memory/flags may never be reordered across calls.
  op.clobbers = bit(AX) | bit(CX) | bit(DX) | flagsMask | (3ULL << 16);
  switch (op.opcode) {
  case OpCode::Call:
  case OpCode::Intrinsic: {
    const auto &call = cast<CallInst>(*op.source);
    if (call.getCallingConv() != CallingConv::C || call.hasOperandBundles() ||
        call.isMustTailCall() || call.isInlineAsm())
      fail("unsupported calling convention, operand bundle, musttail or inline "
           "asm");
    if (op.opcode == OpCode::Call) {
      checkAttributes(call.getAttributes(), call.getFunctionType());
      if (auto *callee = call.getCalledFunction()) {
        if (callee->getCallingConv() != call.getCallingConv())
          fail("inconsistent calling convention at direct call");
        checkAttributes(callee->getAttributes(), callee->getFunctionType());
        for (unsigned i = 0; i < call.arg_size(); ++i) {
          const auto actual = call.getAttributes(),
                     formal = callee->getAttributes();
          if (actual.getParamByValType(i) != formal.getParamByValType(i) ||
              (actual.getParamByValType(i) &&
               actual.getParamAlignment(i) != formal.getParamAlignment(i)) ||
              actual.hasParamAttr(i, Attribute::StructRet) !=
                  formal.hasParamAttr(i, Attribute::StructRet))
            fail("inconsistent byval or sret attributes at direct call");
        }
      }
      mf.calls.emplace(&call, abi::arguments(call.getFunctionType(), mf.dl,
                                             call.getAttributes()));
    }
    mf.leaf = false;
    op.clobbers = callMask;
    op.memoryBarrier = true;
    break;
  }
  case OpCode::Load:
  case OpCode::Store:
    op.memoryBarrier = true;
    break;
  case OpCode::Switch:
    op.clobbers |= bit(R10);
    break;
  case OpCode::Return:
    ++mf.returns;
    break;
  case OpCode::Phi:
  case OpCode::FrameAddr:
    op.clobbers = 0;
    break;
  default:
    break;
  }
}

// Fall-through traces. The sorted seed list avoids re-scanning all unplaced
// blocks at every trace end, even for a large switch with many terminal cases.
void layout(MachineFunction &mf, const CodeGenOptions &opts) {
  std::vector<unsigned> seeds(mf.blocks.size());
  std::iota(seeds.begin(), seeds.end(), 0);
  if (mf.level < 2) {
    mf.order = std::move(seeds);
    return;
  }
  DominatorTree dt(const_cast<Function &>(mf.source));
  LoopInfo loops(dt);
  BranchProbabilityInfo probabilities(mf.source, loops, nullptr, &dt);
  BlockFrequencyInfo frequencies(mf.source, probabilities, loops);
  const auto entry =
      std::max<std::uint64_t>(1, frequencies.getEntryFreq().getFrequency());
  for (unsigned id : seeds) {
    auto &b = mf.blocks[id];
    const auto ratio =
        double(frequencies.getBlockFreq(b.source).getFrequency()) /
        double(entry);
    const auto freq =
        unsigned(std::min(65536.0, opts.native_frequency_weight * ratio));
    b.weight = 1 +
               opts.native_loop_weight *
                   std::min(65536u, loops.getLoopDepth(b.source)) +
               freq;
    b.hotHeader = loops.isLoopHeader(b.source) && ratio >= 1.0;
    if (opts.native_trace)
      errs() << "native hotness " << mf.source.getName() << " block=" << id
             << " depth=" << loops.getLoopDepth(b.source)
             << " relative_frequency=" << ratio << " weight=" << b.weight
             << '\n';
  }
  const auto cold = [&](unsigned id) {
    return id && mf.blocks[id].ops.back().opcode == OpCode::Trap;
  };
  const auto better = [&](unsigned a, unsigned b) {
    if (cold(a) != cold(b))
      return !cold(a);
    if (mf.blocks[a].weight != mf.blocks[b].weight)
      return mf.blocks[a].weight > mf.blocks[b].weight;
    return a < b;
  };
  std::sort(seeds.begin() + 1, seeds.end(), better);
  std::vector<bool> placed(seeds.size());
  for (unsigned seed : seeds) {
    unsigned next = seed;
    while (next != noReg && !placed[next]) {
      const auto here = next;
      placed[here] = true;
      mf.order.push_back(here);
      next = noReg;
      for (const auto &edge : mf.blocks[here].edges) {
        const unsigned succ = edge.target;
        if (!placed[succ] && !cold(succ) &&
            (next == noReg || better(succ, next)))
          next = succ;
      }
    }
  }
}
} // namespace

MachineFunction::MachineFunction(const Function &fn,
                                 const DataLayout &layoutInfo,
                                 const CodeGenOptions &opts)
    : source(fn), dl(layoutInfo), level(static_cast<unsigned>(opts.opt_level)),
      parameters(abi::arguments(fn.getFunctionType(), layoutInfo,
                                fn.getAttributes())) {
  if (fn.empty() || fn.getCallingConv() != CallingConv::C ||
      fn.hasPersonalityFn() || fn.hasComdat() || fn.hasSection() ||
      fn.hasGC() || fn.hasFnAttribute(Attribute::Naked) || fn.hasPrefixData() ||
      fn.hasPrologueData() || fn.getAddressSpace() != 0 ||
      fn.hasFnAttribute(Attribute::ReturnsTwice))
    fail("unsupported function ABI, EH, GC strategy, or section");
  checkAttributes(fn.getAttributes(), fn.getFunctionType());
  if (abi::classify(fn.getReturnType(), dl).memory())
    fail("unsupported lowered return type");
  const auto define = [&](const Value &v) {
    if (v.getType()->isVoidTy())
      return;
    const auto type = abi::classify(v.getType(), dl);
    if (type.memory() && !isOverflowPair(v))
      fail("unsupported lowered value type");
    const auto bank = isa<AllocaInst>(v)          ? RegClass::FrameAddress
                      : v.getType()->isStructTy() ? RegClass::Aggregate
                      : v.getType()->isDoubleTy() ? RegClass::FloatBits
                                                  : RegClass::Gpr;
    ids.emplace(&v, static_cast<VReg>(values.size()));
    values.push_back({&v, bank});
  };
  for (const auto &arg : fn.args()) {
    if (arg.hasStructRetAttr())
      sret = &arg;
    define(arg);
  }
  for (const auto &block : fn) {
    blockID.emplace(&block, unsigned(blocks.size()));
    MachineBlock selected{};
    selected.source = &block;
    blocks.push_back(std::move(selected));
    for (const auto &inst : block)
      define(inst);
  }
  for (unsigned id = 0; id < blocks.size(); ++id) {
    auto &b = blocks[id];
    for (const auto &i : *b.source) {
      MachineOp op{};
      op.source = &i;
      op.opcode = select(i);
      if (!i.getType()->isVoidTy())
        op.def = ids.at(&i);
      if (op.opcode != OpCode::Phi) {
        for (const auto &operand : i.operands()) {
          auto use = ids.find(operand.get());
          if (use != ids.end())
            op.uses.push_back(use->second);
        }
        if (op.opcode == OpCode::Return && sret)
          op.uses.push_back(ids.at(sret));
      }
      lowerEffects(*this, op);
      b.ops.push_back(std::move(op));
    }
    std::unordered_set<unsigned> seen;
    for (const auto *succ : successors(b.source)) {
      const auto target = blockID.at(succ);
      if (!seen.insert(target).second)
        continue;
      auto &edge = b.edges.emplace_back();
      edge.target = target;
      blocks[target].predecessors.push_back(id);
      for (const auto &phi : succ->phis()) {
        const auto *v = phi.getIncomingValueForBlock(b.source);
        edge.parallel.push_back(
            {ids.at(&phi), v, isa<Constant>(v) ? noReg : ids.at(v)});
      }
    }
  }
  layout(*this, opts);
  Position current = 2; // argument definitions share position 1
  for (auto id : order) {
    auto &b = blocks[id];
    b.first = current++;
    for (auto &op : b.ops) {
      op.read = current;
      current += 2;
    }
    b.last = current++;
  }
  verify();
}

const MachineEdge &MachineFunction::edge(const BasicBlock *from,
                                         const BasicBlock *to) const {
  auto target = blockID.at(to);
  for (const auto &e : blocks.at(blockID.at(from)).edges)
    if (e.target == target)
      return e;
  fail("non-CFG edge in PHI lowering");
}

void MachineFunction::verify() const {
  if (order.size() != blocks.size() || order.empty() || order.front() != 0)
    fail("invalid machine block order");
  Position last = 1;
  for (auto id : order) {
    const auto &b = blocks.at(id);
    if (b.first <= last || b.ops.empty() ||
        !b.ops.back().source->isTerminator())
      fail("invalid instruction range or missing terminator");
    last = b.last;
    for (const auto &op : b.ops) {
      for (auto use : op.uses)
        if (use >= values.size())
          fail("unknown virtual use");
      if (op.def != noReg && values.at(op.def).source != op.source)
        fail("machine definition mismatch");
      if (op.opcode == OpCode::Call &&
          (!op.memoryBarrier || op.clobbers != callMask ||
           !calls.count(cast<CallInst>(op.source))))
        fail("call without ABI layout or clobber barrier");
    }
    for (const auto &e : b.edges) {
      const auto *target = blocks.at(e.target).source;
      auto it = target->phis().begin();
      for (const auto &copy : e.parallel) {
        if (it == target->phis().end() || values.at(copy.dest).source != &*it ||
            copy.incoming->getType() != it->getType() ||
            (copy.source == noReg
                 ? !isa<Constant>(copy.incoming)
                 : values.at(copy.source).source != copy.incoming))
          fail("inconsistent PHI transfer");
        ++it;
      }
      if (it != target->phis().end())
        fail("incomplete parallel copy");
    }
  }
}
} // namespace nova::backend::native
