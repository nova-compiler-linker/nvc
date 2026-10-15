#pragma once

#include "nvc/middle/Loops.h"
#include <optional>

namespace nvc::middle {

struct AffineRecurrence {
  const ir::Instruction* phi = nullptr;
  const ir::BasicBlock* header = nullptr;
  const ir::Value* start = nullptr;
  std::uint64_t step_bits = 0; // Modular IR arithmetic, not a no-wrap promise.
};
class ScalarEvolution final {
public:
  ScalarEvolution(ir::Function& function, const LoopInfo& loops);
  bool fresh() const noexcept { return function_.revision() == revision_; }
  const AffineRecurrence* recurrence(const ir::Value& value) const;
  // Proven finite pre-test iterations; nullopt means unknown, including wrapping exits.
  std::optional<std::uint64_t> constantTripCount(const ir::BasicBlock& header) const;
private:
  ir::Function& function_;
  std::uint64_t revision_;
  std::map<const ir::Value*, AffineRecurrence> recurrences_;
  std::map<const ir::BasicBlock*, std::optional<std::uint64_t>> trip_counts_;
  void requireFresh() const;
};

} // namespace nvc::middle
