#pragma once

#include "RegisterAllocator.h"

namespace nova::backend::native {
enum class SlotKind {
  AddressTaken,
  Aggregate,
  Spill,
  ParallelCopy,
  SavedRegister
};
struct FrameObject {
  SlotKind kind;
  int offset;
  unsigned bytes;
  unsigned alignment;
};

// Only spill locations may share storage. Static alloca objects include
// externally registered GC roots: reserve them for the complete invocation,
// regardless of when the last SSA pointer use happened.
struct FrameLayout {
  std::vector<FrameObject> objects;
  std::vector<int> offsets;
  std::vector<int> parallelScratch;
  std::vector<std::pair<Reg, int>> saved;
  int bytes = 0;
  bool hasFrame = true;
  bool sharedReturn = false;
  FrameLayout(const MachineFunction &, const Allocation &, bool trace);
  int offset(VReg) const;
  void verify(const MachineFunction &, const Allocation &) const;

private:
  int reserve(SlotKind kind, unsigned bytes, unsigned alignment);
};
} // namespace nova::backend::native
