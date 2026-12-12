#pragma once

#include "SysV.h"
#include "X86.h"
#include "nova/backend/CodeGen.h"

#include "llvm/IR/Instructions.h"

#include <array>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace nova::backend::native {

// Selection produces *macro* instructions. A macro has an SSA result and
// explicit virtual uses, and is indivisible until expanded by the x86 encoder.
// Retain the source node for constants, predicates and error reporting;
// analysis never changes the input module or depends on LLVM's machine-code
// classes.
using VReg = unsigned;
inline constexpr VReg noReg = std::numeric_limits<VReg>::max();
using Position = std::uint64_t;
using RegMask = std::uint64_t;
constexpr RegMask bit(Reg r) { return RegMask(1) << unsigned(r); }
inline constexpr RegMask xmmMask = 0xffff0000ULL;
inline constexpr RegMask flagsMask = 1ULL << 32;
inline constexpr RegMask callMask = bit(AX) | bit(CX) | bit(DX) | bit(DI) |
                                    bit(SI) | bit(R8) | bit(R9) | bit(R10) |
                                    bit(R11) | xmmMask | flagsMask;
inline constexpr std::array<Reg, 6> intArgs{DI, SI, DX, CX, R8, R9};
inline constexpr std::array<Reg, 5> nonvolatileRegs{BX, R12, R13, R14, R15};

enum class RegClass { Gpr, FloatBits, Aggregate, FrameAddress };
// FloatBits uses bit-preserving GPR/stack homes; expansion moves to and from
// the temporary SSE registers. Aggregate and address-taken storage never alias
// reusable spill slots.
struct VirtualRegister {
  const llvm::Value *source;
  RegClass bank;
  bool scalar() const {
    return bank == RegClass::Gpr || bank == RegClass::FloatBits;
  }
};
enum class OpCode {
  Phi,
  FrameAddr,
  IntALU,
  SseALU,
  FNeg,
  Compare,
  FCompare,
  Return,
  Branch,
  Switch,
  Call,
  Intrinsic,
  Address,
  Load,
  Store,
  Extract,
  Insert,
  Select,
  Convert,
  Trap
};
struct MachineOp {
  OpCode opcode;
  const llvm::Instruction *source;
  VReg def = noReg;
  std::vector<VReg> uses;
  RegMask clobbers = 0;
  bool memoryBarrier = false;
  Position read = 0;
  Position write() const { return read + 1; }
};
struct EdgeCopy {
  VReg dest;
  const llvm::Value *incoming;
  VReg source; // noReg indicates a constant
};
struct MachineEdge {
  unsigned target; // index into blocks, not the layout
  std::vector<EdgeCopy> parallel;
};
struct MachineBlock {
  const llvm::BasicBlock *source;
  unsigned weight = 1;
  bool hotHeader = false;
  Position first = 0, last = 0;
  std::vector<MachineOp> ops;
  std::vector<MachineEdge> edges;
  std::vector<unsigned> predecessors;
};
struct MachineFunction {
  const llvm::Function &source;
  const llvm::DataLayout &dl;
  const unsigned level;
  abi::CallLayout parameters;
  std::unordered_map<const llvm::CallInst *, abi::CallLayout> calls;
  std::vector<VirtualRegister> values;
  std::unordered_map<const llvm::Value *, VReg> ids;
  std::unordered_map<const llvm::BasicBlock *, unsigned> blockID;
  std::vector<MachineBlock> blocks;
  std::vector<unsigned> order;
  const llvm::Argument *sret = nullptr;
  bool leaf = true;
  unsigned returns = 0;
  MachineFunction(const llvm::Function &, const llvm::DataLayout &,
                  const CodeGenOptions &);
  const MachineEdge &edge(const llvm::BasicBlock *,
                          const llvm::BasicBlock *) const;
  void verify() const;
};
} // namespace nova::backend::native
