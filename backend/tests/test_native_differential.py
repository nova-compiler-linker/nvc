"""Run defined LLVM IR on independent numeric oracles and both code generators.

python3 test_native_differential.py NATIVE LLVM [--seed 0x1234] [--dump NEW_DIR]

These arithmetic circuits test modulo IR operations without nsw/nuw, *not*
unchecked Nova arithmetic. Nova's checked path is tested by signed_sum in
native_contract/receiver.ll. Generated failures include the original seed,
arguments and a greedily reduced IR reproducer for the failing circuit.
"""

import argparse
from dataclasses import dataclass
import math
from pathlib import Path
import random
import struct
import tempfile

from native_test_support import compile_ir, linux_tools, run


MASK = (1 << 64) - 1
CONTROL = Path(__file__).resolve().with_name("native_contract") / "control.ll"
TARGET = 'target triple = "x86_64-unknown-linux-gnu"\n'
DEFAULT_SEEDS = (0x4E4F5641, 0xC0FFEE, 0xB01D)
OPS = ("add", "sub", "mul", "xor", "and", "or", "lshr", "ashr", "shl",
       "udiv", "urem", "sdiv", "srem")


def signed(x, width):
    top = 1 << (width - 1)
    return (x ^ top) - top


def evaluate(op, x, y, width):
    """Compute in unbounded Python integers; truncate at each IR definition."""
    if op == "add":
        return x + y
    if op == "sub":
        return x - y
    if op == "mul":
        return x * y
    if op == "xor":
        return x ^ y
    if op == "and":
        return x & y
    if op == "or":
        return x | y
    if op == "lshr":
        return x >> y
    if op == "ashr":
        return signed(x, width) >> y
    if op == "shl":
        return x << y
    if op == "udiv":
        return x // y
    if op == "urem":
        return x % y
    a, b = signed(x, width), signed(y, width)
    # Signed division truncates toward zero, not Python's floor semantics.
    mag = abs(a) // abs(b)
    q = -mag if (a < 0) != (b < 0) else mag
    if op == "sdiv":
        return q
    if op == "srem":
        return a - q * b
    raise ValueError(op)


@dataclass(frozen=True)
class Circuit:
    name: str
    width: int
    steps: tuple

    def oracle(self, x, y):
        mask = (1 << self.width) - 1
        value = x & mask
        for op, arg in self.steps:
            rhs = (y if arg is None else arg) & mask
            value = evaluate(op, value, rhs, self.width) & mask
        return value

    def ir(self):
        lhs, rhs = "%x", "%y"
        w = self.width
        lines = [f"define i64 @{self.name}(i64 %x, i64 %y) {{"]
        if w < 64:
            lines.extend((f"  %a = trunc i64 %x to i{w}", f"  %b = trunc i64 %y to i{w}"))
            lhs, rhs = "%a", "%b"
        for i, (op, arg) in enumerate(self.steps):
            y = rhs if arg is None else str(arg)
            lines.append(f"  %v{i} = {op} i{w} {lhs}, {y}")
            lhs = f"%v{i}"
        if w < 64:
            lines.append(f"  %result = zext i{w} {lhs} to i64")
            lhs = "%result"
        return "\n".join(lines + [f"  ret i64 {lhs}", "}", ""])


def circuits(seed):
    rng = random.Random(seed)
    for w in (8, 16, 32, 64):
        for i, primary in enumerate(OPS):
            steps = []
            for op in (rng.choice(OPS), rng.choice(OPS), primary):
                # Input-dependent mixing prevents short chains of divisions
                # or masks from collapsing every subsequent value to zero.
                steps.append(("xor", None))
                if op in ("lshr", "ashr", "shl"):
                    arg = rng.choice((0, 1, w - 1, rng.randrange(w)))
                elif op in ("udiv", "urem", "sdiv", "srem"):
                    # No divisor 0 or -1 (the signed minimum / -1 is poison).
                    arg = rng.choice((2, 3, 8, -3, -17, 1 << (w - 2)))
                else:
                    arg = rng.getrandbits(w)
                steps.append((op, arg))
            yield Circuit(f"arith_{seed:x}_{w}_{i}", w, tuple(steps))


def float_bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


PREDICATES = ("false", "oeq", "ogt", "oge", "olt", "ole", "one", "ord",
              "uno", "ueq", "ugt", "uge", "ult", "ule", "une", "true")


def comparison_ir():
    lines = ["define i64 @predicates(i64 %a, i64 %b) {",
             "  %x = bitcast i64 %a to double", "  %y = bitcast i64 %b to double"]
    mask = "0"
    for i, pred in enumerate(PREDICATES):
        lines.extend([f"  %p{i} = fcmp {pred} double %x, %y",
                      f"  %b{i} = zext i1 %p{i} to i64",
                      f"  %s{i} = shl i64 %b{i}, {i}",
                      f"  %m{i} = or i64 {mask}, %s{i}"])
        mask = f"%m{i}"
    return "\n".join(lines + [f"  ret i64 {mask}", "}", ""])


def predicate_mask(x, y):
    unordered = math.isnan(x) or math.isnan(y)
    comparisons = (x == y, x > y, x >= y, x < y, x <= y, x != y)
    bits = [False, *(c and not unordered for c in comparisons), not unordered,
            unordered, *(c or unordered for c in comparisons), True]
    return sum(int(bit) << k for k, bit in enumerate(bits))


def fixed_cases():
    for seed in (0, 1, MASK, 0x8123456789abcdef):
        for n in (0, 1, 2, 3, 4, 5, 17, 32, 127):
            a, b, c, total = seed, 17, 41, 0
            for i in range(n):
                total += (2 * a, 3 * (a + b), 5 * (b - c), 7 * (a ^ c))[i % 4]
                a, b, c = b, c, a
            yield "rotate", n, seed, total & MASK
        yield "move_element", seed, 0xFFFFFFFF, (seed - 0xFFFFFFFF) & MASK
        yield "cold_edge", 0, seed, seed
        yield "cold_edge", seed, 77, (7 * seed + 45 + 77) & MASK if seed else 77

    numbers = (0.0, -0.0, 1.0, -9.5, 1.0e-310, math.inf, -math.inf, math.nan)
    for x in numbers:
        for y in numbers:
            yield "predicates", float_bits(x), float_bits(y), predicate_mask(x, y)
    for bits in (*map(float_bits, numbers), 0xFFF8000012345678):
        yield "negate_bits", bits, 0, bits ^ (1 << 63)
    # IEEE round-to-nearest-even: include halfway cases around 2^53 and 2^63.
    for x in (0, 1, 2**53 - 1, 2**53 + 1, 2**53 + 3, 2**63 - 1, 2**63,
              2**63 + 1024, 2**63 + 1025, 2**63 + 3072, MASK - 2047, MASK):
        yield "to_double_bits", x, 0, float_bits(float(x))
    # Keep all inputs strictly below 2^64 so fptoui is defined.
    for x in (0.0, -0.0, 1.99, 1234.25, float(2**63 - 1024), float(2**63),
              float(2**63 + 2048), float(2**64 - 2048)):
        yield "to_uint", float_bits(x), 0, int(x)


def circuit_cases(circuit):
    w = circuit.width
    for x in (0, 1, 127, 128, 255, 256, 2**(w-1)-1, 2**(w-1), 2**(w-1)+1, MASK):
        for y in (0, MASK, 0xF055A5519C72A553):
            yield circuit.name, x, y, circuit.oracle(x, y)


def harness(cases):
    names = sorted({name for name, *_ in cases})
    lines = ["#include <stdint.h>", "#include <stdio.h>", "#include <inttypes.h>"]
    lines.extend(f"extern uint64_t {f}(uint64_t, uint64_t);" for f in names)
    lines.extend(["struct Spec { uint64_t (*fn)(uint64_t, uint64_t); uint64_t x, y, want; };",
                  "static const struct Spec cases[] = {"])
    for name, x, y, want in cases:
        lines.append(f"    {{{name}, {x}ULL, {y}ULL, {want}ULL}},")
    lines.append(r"""
};
int main(void) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const struct Spec *p = &cases[i];
        uint64_t actual = p->fn(p->x, p->y);
        if (actual != p->want) {
            printf("%zu %" PRIu64 "\n", i, actual);
            return 0;
        }
    }
    puts("OK");
    return 0;
}""")
    return "\n".join(lines) + "\n"


def compile_oracle(root, cases):
    source = root / "check.c"
    obj = root / "check.o"
    source.write_text(harness(cases))
    run(*CC, "-std=c11", "-c", source, "-o", obj)
    return obj


def execute(root, engine, opt, form, src, oracle):
    artifact, exe = root / ("test." + form), root / "check"
    compile_ir(engine, src, artifact, opt)
    run(*CC, "-no-pie", oracle, artifact, "-o", exe)
    result = run(exe).stdout.strip()
    if result == "OK":
        return None
    index, actual = result.split()
    return int(index), int(actual)


def reduce_failure(engine, opt, form, original, x, y):
    # Remove one operation at a time. Every candidate has well-typed SSA and
    # defined arithmetic by construction. Keep a change only on a value mismatch.
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        source = root / "repro.ll"

        def mismatch(circuit):
            source.write_text(TARGET + circuit.ir())
            driver = compile_oracle(root, [(circuit.name, x, y, circuit.oracle(x, y))])
            return execute(root, engine, opt, form, source, driver) is not None

        if not mismatch(original):
            return "Only reproduced in the full module; rerun the seed with --dump."
        result = original
        for k in reversed(range(len(original.steps))):
            smaller = Circuit(result.name, result.width, result.steps[:k] + result.steps[k+1:])
            if mismatch(smaller):
                result = smaller
        return f"reduced expected={result.oracle(x, y)}\n" + TARGET + result.ir()


def check(root, seeds):
    generated = [c for seed in seeds for c in circuits(seed)]
    by_name = {c.name: c for c in generated}
    cases = list(fixed_cases()) + [row for c in generated for row in circuit_cases(c)]
    source = root / "test.ll"
    source.write_text(TARGET + CONTROL.read_text() + comparison_ir() +
                      "".join(c.ir() for c in generated))
    oracle = compile_oracle(root, cases)
    print(f"seeds: {', '.join(hex(s) for s in seeds)}; {len(generated)} arithmetic circuits")
    for engine, opt, form in [(LLVM, 0, "o"), (LLVM, 2, "o"), (NATIVE, 0, "o"),
                              (NATIVE, 1, "o"), (NATIVE, 2, "o"), (NATIVE, 3, "o"),
                              (NATIVE, 0, "s"), (NATIVE, 1, "s"), (NATIVE, 2, "s"),
                              (NATIVE, 3, "s")]:
        mode = f"{engine.name} O{opt} .{form}"
        failure = execute(root, engine, opt, form, source, oracle)
        if failure is not None:
            index, actual = failure
            name, x, y, expected = cases[index]
            details = ""
            if name in by_name:
                details = reduce_failure(engine, opt, form, by_name[name], x, y)
            raise AssertionError(f"{mode}: {name}({x}, {y}) expected {expected}, "
                                 f"got {actual}\n{details}")
        print(f"{mode}: {len(cases)} value checks passed")


if __name__ == "__main__":
    NATIVE, LLVM, CC = linux_tools()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", action="append", type=lambda s: int(s, 0))
    parser.add_argument("--dump", type=Path, help="keep generated source in a new directory")
    args = parser.parse_args()
    seeds = args.seed or DEFAULT_SEEDS
    if len(set(seeds)) != len(seeds) or any(s < 0 for s in seeds):
        parser.error("use distinct, nonnegative seeds")
    if args.dump:
        args.dump.mkdir(parents=True, exist_ok=False)
        check(args.dump, seeds)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            check(Path(tmp), seeds)
