#include "RegisterAllocator.h"

#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <deque>
#include <set>
#include <stdexcept>

namespace nova::backend::native {
namespace {
using Set = std::set<VReg>;
struct BlockFlow {
  Set defined, upward, edgeUses, in, out;
};

std::vector<LiveRange> analyze(const MachineFunction &mf) {
  std::vector<BlockFlow> flow(mf.blocks.size());
  std::vector<LiveRange> ranges(mf.values.size());
  std::vector<Position> calls;
  for (auto index : mf.order) {
    const auto &b = mf.blocks[index];
    auto &state = flow[index];
    if (!index) {
      for (const auto &arg : mf.source.args())
        state.defined.insert(mf.ids.at(&arg));
    }
    for (const auto &op : b.ops) {
      for (auto id : op.uses) {
        if (!mf.values[id].scalar())
          continue;
        ranges[id].benefit += b.weight;
        if (!state.defined.count(id))
          state.upward.insert(id);
      }
      if (op.def != noReg)
        state.defined.insert(op.def);
      if (op.clobbers & bit(R11))
        calls.push_back(op.read);
    }
    for (const auto &edge : b.edges) {
      for (const auto &copy : edge.parallel) {
        if (copy.source == noReg || !mf.values[copy.source].scalar())
          continue;
        state.edgeUses.insert(copy.source);
        // Weight a cold edge according to its destination, not its hot branch.
        ranges[copy.source].benefit +=
            std::min(b.weight, mf.blocks[edge.target].weight);
      }
    }
  }
  // Recompute only predecessors of changed live-in sets. PHI sources belong
  // to the incoming edge, PHI destinations to the beginning of the successor.
  std::deque<unsigned> queue(mf.order.rbegin(), mf.order.rend());
  std::vector<bool> queued(mf.blocks.size(), true);
  while (!queue.empty()) {
    const auto id = queue.front();
    queue.pop_front();
    queued[id] = false;
    auto &state = flow[id];
    state.out = state.edgeUses;
    for (const auto &edge : mf.blocks[id].edges) {
      const auto &in = flow[edge.target].in;
      state.out.insert(in.begin(), in.end());
    }
    auto in = state.upward;
    for (auto v : state.out)
      if (!state.defined.count(v))
        in.insert(v);
    if (in == state.in)
      continue;
    state.in = std::move(in);
    for (auto pred : mf.blocks[id].predecessors) {
      if (!queued[pred]) {
        queue.push_back(pred);
        queued[pred] = true;
      }
    }
  }

  for (auto index : mf.order) {
    const auto &b = mf.blocks[index];
    const auto &state = flow[index];
    std::map<VReg, LiveSegment> local;
    auto touch = [&](VReg v, Position pos) {
      if (v == noReg || !mf.values[v].scalar())
        return;
      auto &seg = local.try_emplace(v, LiveSegment{pos, pos}).first->second;
      seg.start = std::min(seg.start, pos);
      seg.end = std::max(seg.end, pos);
    };
    if (!index)
      for (const auto &arg : mf.source.args())
        touch(mf.ids.at(&arg), 1);
    for (auto v : state.in)
      touch(v, b.first);
    for (const auto &op : b.ops) {
      for (auto use : op.uses)
        touch(use, op.read);
      touch(op.def, op.opcode == OpCode::Phi ? b.first : op.write());
    }
    for (auto v : state.out)
      touch(v, b.last);
    for (const auto &[v, seg] : local) {
      auto &range = ranges[v];
      const auto it = std::lower_bound(calls.begin(), calls.end(), seg.start);
      range.touchesCall |= it != calls.end() && *it <= seg.end;
      auto &pieces = range.segments;
      if (!pieces.empty() && pieces.back().end + 1 == seg.start)
        pieces.back().end = seg.end;
      else
        pieces.push_back(seg);
    }
  }
  for (auto &range : ranges) {
    Position duration = 0;
    for (const auto &seg : range.segments)
      duration += seg.end - seg.start + 1;
    if (duration)
      range.benefit /= double(duration);
  }
  return ranges;
}

// A physical register can be free in a hole of another interval. Keep disjoint
// segments by end position, not just an active set based on the convex hull.
class Occupancy {
  struct Entry {
    Position start;
    VReg owner;
  };
  std::map<Position, Entry> segments;

public:
  // A single interfering owner may be evicted as a unit. Multiple distinct
  // interfering owners make this register unavailable for the current range.
  static constexpr VReg many = noReg - 1;
  VReg conflict(const LiveRange &range) const {
    auto owner = noReg;
    for (const auto &piece : range.segments) {
      for (auto it = segments.lower_bound(piece.start);
           it != segments.end() && it->second.start <= piece.end; ++it) {
        if (owner != noReg && owner != it->second.owner)
          return many;
        owner = it->second.owner;
      }
    }
    return owner;
  }
  void occupy(const LiveRange &range, VReg owner) {
    for (const auto &piece : range.segments)
      if (!segments.emplace(piece.end, Entry{piece.start, owner}).second)
        throw std::logic_error("duplicate machine live segment");
  }
  void release(const LiveRange &range) {
    for (const auto &piece : range.segments)
      segments.erase(piece.end);
  }
};

// Coalesce the entry copy with its fixed ABI location when the live range
// cannot intersect a call. CX and DX are not candidates: instruction
// expansion uses them as scratch even for ordinary arithmetic.
std::optional<Reg> incoming(const MachineFunction &mf, const LiveRange &range,
                            VReg id) {
  const auto *arg = llvm::dyn_cast<llvm::Argument>(mf.values[id].source);
  if (!arg || mf.level < 2 || range.touchesCall)
    return {};
  const auto &loc = mf.parameters.args.at(arg->getArgNo());
  if (loc.regCount != 1 || loc.regs[0].onStack ||
      loc.regs[0].kind != abi::Eightbyte::Integer)
    return {};
  const auto reg = intArgs.at(loc.regs[0].index);
  if (reg == CX || reg == DX)
    return {};
  return reg;
}
bool eligibleVolatile(const MachineFunction &mf, const LiveRange &range,
                      VReg id) {
  // Incoming ABI registers are still being copied in the prologue. Never
  // assign an argument home over an unconsumed argument, even in a leaf.
  return mf.level >= 3 && !range.touchesCall &&
         !llvm::isa<llvm::Argument>(mf.values[id].source);
}

void assignRegisters(const MachineFunction &mf, Allocation &alloc,
                     const std::vector<VReg> &order) {
  std::array<Occupancy, 16> physical;
  for (auto id : order) {
    const auto &range = alloc.ranges[id];
    if (!range.benefit)
      continue;
    std::optional<Reg> reg;
    auto victim = noReg;
    auto consider = [&](Reg candidate) {
      if (reg && victim == noReg)
        return;
      const auto owner = physical[candidate].conflict(range);
      if (owner == Occupancy::many)
        return;
      if (owner == noReg ||
          (alloc.ranges[owner].benefit < range.benefit &&
           (victim == noReg ||
            alloc.ranges[owner].benefit < alloc.ranges[victim].benefit))) {
        reg = candidate;
        victim = owner;
      }
    };
    // A dying operand may share a full-width bitcast's result. Test all
    // segments, including loop backedges, before accepting the preference.
    if (const auto *copy =
            llvm::dyn_cast<llvm::BitCastInst>(mf.values[id].source)) {
      const auto it = mf.ids.find(copy->getOperand(0));
      if (it != mf.ids.end() && alloc.homes[it->second].reg) {
        const auto old = *alloc.homes[it->second].reg;
        if ((bit(old) & callMask) == 0 || eligibleVolatile(mf, range, id))
          consider(old);
      }
    }
    if (auto reg = incoming(mf, range, id))
      consider(*reg);
    if (eligibleVolatile(mf, range, id))
      for (auto r : {SI, DI, R8, R9})
        consider(r);
    for (auto r : nonvolatileRegs)
      consider(r);
    if (!reg)
      continue;
    if (victim != noReg) {
      physical[*reg].release(alloc.ranges[victim]);
      alloc.homes[victim].reg.reset();
    }
    alloc.homes[id].reg = reg;
    physical[*reg].occupy(range, id);
  }
}

void splitColdEdges(const MachineFunction &mf, Allocation &alloc) {
  // R10 is carried across a conditional branch until the target prologue
  // performs the store. Require a unique entry there and no other use.
  for (const auto &b : mf.blocks) {
    if (b.ops.size() < 2 || b.ops.back().opcode != OpCode::Branch ||
        b.edges.size() != 2)
      continue;
    const auto &definition = b.ops[b.ops.size() - 2];
    const auto id = definition.def;
    if (id == noReg || alloc.homes[id].spill == noReg ||
        definition.opcode == OpCode::Phi)
      continue;
    const auto *v = mf.values[id].source;
    const llvm::BasicBlock *target = nullptr;
    for (auto *user : v->users()) {
      const auto *i = llvm::dyn_cast<llvm::Instruction>(user);
      if (!i || llvm::isa<llvm::PHINode>(i) ||
          (target && i->getParent() != target)) {
        target = nullptr;
        break;
      }
      target = i->getParent();
    }
    if (!target || target == b.source ||
        target->getSinglePredecessor() != b.source)
      continue;
    const auto cold = mf.blockID.at(target);
    if (mf.blocks[cold].weight * 3 >= b.weight)
      continue;
    alloc.deferred[id] = true;
    alloc.coldIncoming.emplace(cold, id);
  }
}

void splitLocal(const MachineFunction &mf, Allocation &alloc) {
  // Within a call-free region, cache a repeatedly used spill in R11. No
  // register state crosses edges and the home is written through, so joins
  // and safepoints never depend on a particular predecessor's cache state.
  for (auto index : mf.order) {
    const auto &b = mf.blocks[index];
    std::map<VReg, std::vector<Position>> touches;
    std::vector<LocalSlice> candidates;
    Set written;
    auto flush = [&] {
      for (const auto &[v, sites] : touches) {
        if (sites.size() < 2)
          continue;
        candidates.push_back(
            {v, sites.front(), sites.back(), !written.count(v)});
      }
      touches.clear();
      written.clear();
    };
    for (const auto &op : b.ops) {
      if (op.clobbers & bit(R11)) {
        flush();
        continue;
      }
      for (auto use : op.uses)
        if (alloc.homes[use].spill != noReg)
          touches[use].push_back(op.read);
      if (op.def != noReg && alloc.homes[op.def].spill != noReg &&
          !alloc.deferred[op.def] && op.opcode != OpCode::Phi) {
        touches[op.def].push_back(op.write());
        written.insert(op.def);
      }
    }
    flush();
    auto &chosen = alloc.localSlices[index];
    std::sort(candidates.begin(), candidates.end(),
              [](const auto &l, const auto &r) {
                return l.end != r.end ? l.end < r.end : l.value < r.value;
              });
    for (auto s : candidates) {
      if (!chosen.empty() && chosen.back().end >= s.begin - 1)
        continue;
      chosen.push_back(s);
    }
  }
}
} // namespace

Allocation::Allocation(const MachineFunction &mf, bool trace)
    : homes(mf.values.size()), ranges(analyze(mf)), deferred(mf.values.size()),
      localSlices(mf.blocks.size()) {
  std::vector<VReg> order;
  for (VReg id = 0; id < homes.size(); ++id)
    if (mf.values[id].scalar())
      order.push_back(id);
  std::sort(order.begin(), order.end(), [&](VReg l, VReg r) {
    const auto a = ranges[l].segments.front().start,
               b = ranges[r].segments.front().start;
    return a != b ? a < b : l < r;
  });
  if (mf.level)
    assignRegisters(mf, *this, order);

  // The baseline deliberately uses distinct permanent homes. In optimized
  // modes recycle slots after the *last* segment, never across a live hole.
  std::map<std::pair<Position, unsigned>, unsigned> busy;
  for (auto id : order) {
    if (homes[id].reg)
      continue;
    const auto &segments = ranges[id].segments;
    if (mf.level && !busy.empty() &&
        busy.begin()->first.first < segments.front().start) {
      homes[id].spill = busy.begin()->second;
      busy.erase(busy.begin());
    } else
      homes[id].spill = spillCount++;
    if (mf.level)
      busy.emplace(std::make_pair(segments.back().end, homes[id].spill),
                   homes[id].spill);
  }
  if (mf.level >= 2) {
    splitColdEdges(mf, *this);
    splitLocal(mf, *this);
  }
  verify(mf);
  if (trace) {
    for (auto id : order) {
      auto &os = llvm::errs();
      os << "native allocate " << mf.source.getName() << " value=";
      mf.values[id].source->printAsOperand(os, false);
      os << " segments=" << ranges[id].segments.size()
         << " cost=" << ranges[id].benefit;
      if (homes[id].reg)
        os << " physical=" << unsigned(*homes[id].reg);
      else
        os << " spill=" << homes[id].spill;
      os << '\n';
    }
    for (const auto &[block, id] : coldIncoming)
      llvm::errs() << "native cold spill " << mf.source.getName()
                   << " block=" << block << " v=" << id << '\n';
    for (auto block : mf.order)
      for (auto &s : localSlices[block])
        llvm::errs() << "native spill split " << mf.source.getName()
                     << " block=" << block << " v=" << s.value
                     << " reload=" << s.reload << '\n';
  }
}

void Allocation::verify(const MachineFunction &mf) const {
  std::array<Occupancy, 16> regs;
  std::vector<Occupancy> spills(spillCount);
  for (VReg v = 0; v < homes.size(); ++v) {
    const auto &p = homes[v];
    if (!mf.values[v].scalar()) {
      if (p.reg || p.spill != noReg)
        throw std::logic_error("address/aggregate in scalar pool");
      continue;
    }
    if (p.reg.has_value() == (p.spill != noReg) || ranges[v].segments.empty())
      throw std::logic_error("missing or ambiguous allocation");
    if (p.reg &&
        !(std::count(nonvolatileRegs.begin(), nonvolatileRegs.end(), *p.reg) ||
          ((*p.reg == SI || *p.reg == DI || *p.reg == R8 || *p.reg == R9) &&
           (eligibleVolatile(mf, ranges[v], v) ||
            incoming(mf, ranges[v], v) == p.reg))))
      throw std::logic_error("live range crosses a fixed register clobber");
    auto &owner = p.reg ? regs.at(*p.reg) : spills.at(p.spill);
    if (owner.conflict(ranges[v]) != noReg)
      throw std::logic_error("overlapping locations");
    owner.occupy(ranges[v], v);
  }
  for (auto block : mf.order) {
    const auto &ops = mf.blocks[block].ops;
    Position last = 0;
    for (const auto &slice : localSlices[block]) {
      if (slice.begin <= last || slice.begin > slice.end ||
          homes.at(slice.value).spill == noReg)
        throw std::logic_error("invalid split interval");
      auto it = std::lower_bound(
          ops.begin(), ops.end(), slice.begin,
          [](const auto &op, Position p) { return op.write() < p; });
      if (it == ops.end() || (!slice.reload && it->def != slice.value))
        throw std::logic_error("split without a defining instruction");
      for (; it != ops.end() && it->read <= slice.end; ++it)
        if (it->clobbers & bit(R11))
          throw std::logic_error("split crossing a call");
      last = slice.end;
    }
  }
}
} // namespace nova::backend::native
