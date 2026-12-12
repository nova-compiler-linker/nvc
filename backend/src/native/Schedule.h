#pragma once

#include "Object.h"

#include <algorithm>
#include <array>
#include <utility>

namespace nova::backend::native {

// Only independent, register-only instructions may enter a scheduling window.
// The x86 selector flushes the window *before* memory, flags, control flow,
// alignment, labels and relocations; no inference about aliasing is needed.
class RegisterWindow {
  static constexpr unsigned Capacity = 24;
  static constexpr unsigned MaxInstructionSize = 15;
  struct Instruction {
    std::size_t offset;
    std::string assembly;
    std::uint32_t reads, writes;
    unsigned latency;
  };

  std::array<Instruction, Capacity> sequence;
  unsigned count = 0;

  static bool depends(const Instruction &earlier, const Instruction &later) {
    // RAW, WAW and WAR all matter after allocation. Partial GPR writes have
    // an extra source dependency on the preserved high bits.
    return (earlier.writes & (later.reads | later.writes)) ||
           (earlier.reads & later.writes);
  }

public:
  void append(Program &program, std::string line, std::uint32_t reads,
              std::uint32_t writes, unsigned latency) {
    if (count == Capacity)
      flush(program);
    sequence[count++] = {program.text.bytes.size(), std::move(line), reads,
                         writes, latency};
  }

  void flush(Program &program) {
    if (!count)
      return;
    auto &bytes = program.text.bytes;
    // In reverse order every successor's critical-path length is known.
    // Use bounded bitsets rather than allocating a graph for each window.
    std::array<std::uint32_t, Capacity> waiting{};
    std::array<unsigned, Capacity> score{};
    for (unsigned i = count; i-- > 0;) {
      for (unsigned j = i + 1; j < count; ++j) {
        if (depends(sequence[i], sequence[j])) {
          waiting[j] |= (1u << i);
          score[i] = std::max(score[i], score[j]);
        }
      }
      score[i] += sequence[i].latency;
    }

    std::array<std::uint8_t, Capacity * MaxInstructionSize> reordered;
    auto dest = reordered.begin();
    std::uint32_t done = 0;
    for (unsigned ordinal = 0; ordinal < count; ++ordinal) {
      unsigned choice = count;
      for (unsigned i = 0; i < count; ++i) {
        if ((done & (1u << i)) || (waiting[i] & ~done))
          continue;
        if (choice == count || score[i] > score[choice])
          choice = i; // original order breaks ties deterministically
      }
      if (choice == count)
        throw std::logic_error("unsatisfiable x86 schedule");
      done |= 1u << choice;
      const auto &op = sequence[choice];
      const auto end =
          choice + 1 == count ? bytes.size() : sequence[choice + 1].offset;
      if (end > bytes.size() || end <= op.offset ||
          end - op.offset > MaxInstructionSize)
        throw std::logic_error("bad instruction extent in x86 schedule");
      dest = std::copy(bytes.begin() + op.offset, bytes.begin() + end, dest);
      if (program.emitAssembly)
        program.assembly << '\t' << op.assembly << '\n';
    }
    std::copy(reordered.begin(), dest, bytes.begin() + sequence[0].offset);
    count = 0;
  }
};
} // namespace nova::backend::native
