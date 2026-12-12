#include "FrameLayout.h"
#include "llvm/IR/Constants.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <stdexcept>

namespace nova::backend::native {
namespace {
constexpr unsigned maxFrameBytes = 16U * 1024 * 1024;
}
int FrameLayout::reserve(SlotKind kind, unsigned size, unsigned align) {
  const auto end = alignedOffset(std::uint64_t(bytes) + size, align);
  if (!size || align > 16 || end > maxFrameBytes)
    throw std::runtime_error("stack frame exceeds supported size or alignment");
  bytes = int(end);
  objects.push_back({kind, -bytes, size, align});
  return -bytes;
}

FrameLayout::FrameLayout(const MachineFunction &mf,
                         const Allocation &allocation, bool trace)
    : offsets(mf.values.size(), 0) {
  std::vector<int> spills;
  for (unsigned i = 0; i < allocation.spillCount; ++i)
    spills.push_back(reserve(SlotKind::Spill, 8, 8));

  for (VReg id = 0; id < mf.values.size(); ++id) {
    const auto &v = mf.values[id];
    if (v.bank == RegClass::FrameAddress) {
      const auto &a = llvm::cast<llvm::AllocaInst>(*v.source);
      const auto *count = llvm::dyn_cast<llvm::ConstantInt>(a.getArraySize());
      if (!count || count->getValue().ugt(maxFrameBytes) ||
          !a.isStaticAlloca() || a.getAddressSpace() != 0 ||
          a.isUsedWithInAlloca() || a.isSwiftError() ||
          a.getAlign().value() > 16)
        throw std::runtime_error(
            "unsupported dynamic or over-aligned frame object");
      const auto size = mf.dl.getTypeAllocSize(a.getAllocatedType());
      const auto n = count->getZExtValue();
      if (size.isScalable() || (n && size.getFixedValue() > maxFrameBytes / n))
        throw std::runtime_error("oversized or scalable stack allocation");
      const auto objectSize =
          std::max<std::uint64_t>(1, size.getFixedValue() * n);
      offsets[id] = reserve(SlotKind::AddressTaken, unsigned(objectSize),
                            unsigned(a.getAlign().value()));
    } else if (v.bank == RegClass::Aggregate) {
      offsets[id] = reserve(SlotKind::Aggregate, 16, 8);
    } else if (allocation.homes[id].spill != noReg) {
      offsets[id] = spills.at(allocation.homes[id].spill);
    }
  }

  // One copy is always acyclic. Wider parallel sets use a two-phase transfer:
  // snapshot every incoming word before overwriting any destination.
  std::size_t largest = 0;
  for (const auto &b : mf.blocks)
    for (const auto &e : b.edges)
      largest = std::max(largest, e.parallel.size());
  if (largest > 1)
    for (std::size_t i = 0; i < largest; ++i)
      parallelScratch.push_back(reserve(SlotKind::ParallelCopy, 16, 8));
  for (auto reg : nonvolatileRegs)
    if (std::any_of(allocation.homes.begin(), allocation.homes.end(),
                    [reg](const auto &home) { return home.reg == reg; }))
      saved.emplace_back(reg, reserve(SlotKind::SavedRegister, 8, 8));
  bytes = int(alignedOffset(unsigned(bytes), 16));
  hasFrame =
      !(mf.level && bytes == 0 && mf.leaf && mf.parameters.stackBytes == 0);
  sharedReturn = mf.level >= 2 && mf.returns > 1 && hasFrame;
  verify(mf, allocation);
  if (trace)
    llvm::errs() << "native frame " << mf.source.getName() << " bytes=" << bytes
                 << " spill_slots=" << spills.size()
                 << " saved=" << saved.size()
                 << " parallel_scratch=" << parallelScratch.size() << '\n';
}

int FrameLayout::offset(VReg id) const {
  auto at = offsets.at(id);
  if (!at)
    throw std::logic_error("no stack object for register resident value");
  return at;
}

void FrameLayout::verify(const MachineFunction &mf,
                         const Allocation &allocation) const {
  if ((bytes & 15) || (!hasFrame && (!mf.leaf || !objects.empty())))
    throw std::logic_error("invalid frame alignment or missing frame pointer");
  int previous = 0;
  for (const auto &object : objects) {
    if (object.offset + int(object.bytes) > previous ||
        object.offset < -bytes || (-object.offset) % object.alignment)
      throw std::logic_error("misaligned or overlapping frame objects");
    previous = object.offset;
  }
  for (VReg id = 0; id < mf.values.size(); ++id) {
    if ((offsets[id] != 0) == allocation.homes[id].reg.has_value())
      throw std::logic_error("allocation and frame disagree on value storage");
    auto reg = allocation.homes[id].reg;
    if (reg && !(bit(*reg) & callMask) &&
        std::none_of(saved.begin(), saved.end(),
                     [reg](auto slot) { return slot.first == *reg; }))
      throw std::logic_error("missing callee-save restore location");
  }
}
} // namespace nova::backend::native
