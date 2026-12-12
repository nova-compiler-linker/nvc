#pragma once

#include "MachineIR.h"

#include <map>
#include <optional>
#include <vector>

namespace nova::backend::native {
struct LiveSegment {
  Position start, end; // closed interval; a use precedes its result definition
};
struct LiveRange {
  std::vector<LiveSegment> segments;
  double benefit = 0;
  bool touchesCall = false;
};
struct LocationPlan {
  std::optional<Reg> reg;
  unsigned spill = noReg; // index into the frame's scalar spill pool
};

// The backing stack location is stable throughout a local split. Reload only
// once, or use the value directly after a write-through definition. Registers
// R10 and R11 are reserved and never enter the global allocation pool.
struct LocalSlice {
  VReg value;
  Position begin, end;
  bool reload;
};
struct Allocation {
  std::vector<LocationPlan> homes;
  std::vector<LiveRange> ranges;
  unsigned spillCount = 0;
  std::map<unsigned, VReg> coldIncoming;
  std::vector<bool> deferred;
  std::vector<std::vector<LocalSlice>> localSlices;
  Allocation(const MachineFunction &, bool trace);
  void verify(const MachineFunction &) const;
};
} // namespace nova::backend::native
