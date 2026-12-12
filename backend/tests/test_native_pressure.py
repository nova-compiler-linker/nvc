"""Exercise machine-level liveness, edge transfers and overflow flags.

python3 -B test_native_pressure.py NATIVE_BACKEND LLVM_BACKEND

The expected values are computed independently with arbitrary-precision
integers. Every loop iteration performs an external call with stack arguments,
then takes one of two paths before rotating a set of live loop-carried values.
No measured performance or behavior of either compiler defines the oracle.
"""

from pathlib import Path
import tempfile

from native_test_support import compile_ir, linux_tools, run


MASK = (1 << 64) - 1
WIDTHS = (1, 8, 16, 32, 64)
PRESSURES = (4, 8, 16, 31)
KINDS = ("sadd", "uadd", "ssub", "usub", "smul", "umul")
SALT = 0x9E3779B97F4A7C15
HARNESS = r"""
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>

struct Pair { uint64_t value, flag; };
typedef struct Pair (*kernel)(uint64_t, uint64_t);
struct Check {
  kernel call;
  const char *name;
  uint64_t a, b, value, flag;
};
uint64_t mix(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
             uint64_t e, uint64_t f, uint64_t g, uint64_t h) {
  return (a ^ b) + 3*c + 5*d + 7*e + 11*f + 13*g + 17*h;
}
"""

CHECK = r"""
int main(void) {
  for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
    const struct Check *c = cases + i;
    struct Pair got = c->call(c->a, c->b);
    if (got.value != c->value || got.flag != c->flag) {
      fprintf(stderr, "%s(%" PRIu64 ",%" PRIu64 "): got (%" PRIu64 ",%" PRIu64
              "), expected (%" PRIu64 ",%" PRIu64 ")\n", c->name, c->a, c->b,
              got.value, got.flag, c->value, c->flag);
      return 1;
    }
  }
  return 0;
}
"""


# Both a large local array and a caller-owned byval payload span several
# pages. Keep the original bytes live across the call to verify copy isolation.
LARGE = """
define i64 @large_copy(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f,
                       i64 %g, ptr byval([32779 x i8]) align 16 %p) {
  %last = getelementptr i8, ptr %p, i64 32778
  %v = load i8, ptr %last
  store i8 0, ptr %last
  %z = zext i8 %v to i64
  %t = add i64 %a, %g
  %out = add i64 %t, %z
  ret i64 %out
}
define {i64,i64} @large_frame(i64 %seed, i64 %salt) {
  %buf = alloca [32779 x i8], align 16
  %last = getelementptr i8, ptr %buf, i64 32778
  store i8 231, ptr %last
  %copied = call i64 @large_copy(i64 %seed, i64 2, i64 3, i64 4, i64 5,
                                 i64 6, i64 %salt, ptr byval([32779 x i8]) align 16 %buf)
  %after = load i8, ptr %last
  %wide = zext i8 %after to i64
  %pair = insertvalue {i64,i64} poison, i64 %copied, 0
  %res = insertvalue {i64,i64} %pair, i64 %wide, 1
  ret {i64,i64} %res
}
"""


def result_lines(value, flag):
    return [
        f"  %first = insertvalue {{i64, i64}} poison, i64 {value}, 0",
        f"  %both = insertvalue {{i64, i64}} %first, i64 {flag}, 1",
        "  ret {i64, i64} %both", "}", ""
    ]


def pressure_ir(size):
    lines = [f"define {{i64, i64}} @pressure_{size}(i64 %seed, i64 %rounds) {{",
             "entry:"]
    for j in range(size):
        lines.append(f"  %a{j} = add i64 %seed, {(SALT * j) & MASK}")
    lines += ["  br label %head", "head:",
              "  %i = phi i64 [0, %entry], [%inc, %latch]"]
    for j in range(size):
        lines.append(f"  %v{j} = phi i64 [%a{j}, %entry], [%x{(j+1) % size}, %latch]")
    args = ", ".join(f"i64 %v{j % size}" for j in range(8))
    lines += ["  %more = icmp ult i64 %i, %rounds",
              "  br i1 %more, label %body, label %exit", "body:",
              f"  %key = call i64 @mix({args})",
              "  %test = xor i64 %i, %key", "  %bit = trunc i64 %test to i1",
              "  br i1 %bit, label %left, label %right"]
    for prefix, opcode in (("left", "xor"), ("right", "add")):
        lines.append(prefix + ":")
        for j in range(size):
            lines.append(f"  %{prefix}{j} = {opcode} i64 %v{j}, %key")
        lines.append("  br label %latch")
    lines.append("latch:")
    for j in range(size):
        lines.append(f"  %x{j} = phi i64 [%left{j}, %left], [%right{j}, %right]")
    lines += ["  %inc = add i64 %i, 1", "  br label %head", "exit:"]
    total = "0"
    for j in range(size):
        lines.append(f"  %t{j} = add i64 {total}, %v{j}")
        total = f"%t{j}"
    return lines + result_lines(total, "%v0")


def pressure_oracle(size, seed, rounds):
    v = [(seed + SALT * j) & MASK for j in range(size)]
    for i in range(rounds):
        key = (v[0] ^ v[1]) + sum(k * v[j % size] for j, k in
                                  enumerate((3, 5, 7, 11, 13, 17), start=2))
        key &= MASK
        if (i ^ key) & 1:
            v = [x ^ key for x in v]
        else:
            v = [(x + key) & MASK for x in v]
        v = v[1:] + v[:1]
    return sum(v) & MASK, v[0]


def overflow_ir(kind, width):
    ty = f"i{width}"
    op = f"llvm.{kind}.with.overflow.{ty}"
    pair = f"{{{ty}, i1}}"
    lines = [f"declare {pair} @{op}({ty}, {ty})",
             f"define {{i64, i64}} @{kind}_{width}(i64 %a, i64 %b) {{"]
    x, y = "%a", "%b"
    if width < 64:
        lines += [f"  %x = trunc i64 %a to {ty}", f"  %y = trunc i64 %b to {ty}"]
        x, y = "%x", "%y"
    lines += [f"  %raw = call {pair} @{op}({ty} {x}, {ty} {y})",
              f"  %v = extractvalue {pair} %raw, 0",
              f"  %bad = extractvalue {pair} %raw, 1",
              "  %flag = zext i1 %bad to i64"]
    if width < 64:
        lines.append(f"  %res = zext {ty} %v to i64")
    return lines + result_lines("%res" if width < 64 else "%v", "%flag")


def overflow_oracle(kind, width, x, y):
    mask = (1 << width) - 1
    sign = (1 << (width - 1)) if kind[0] == "s" else 0
    a, b = ((t ^ sign) - sign for t in (x, y))
    value = {"add": a + b, "sub": a - b, "mul": a * b}[kind[1:]]
    return value & mask, int(not -sign <= value <= mask - sign)


def generate(ir, harness):
    funcs, cases = [], []
    lines = ['target triple = "x86_64-unknown-linux-gnu"',
             'declare i64 @mix(' + ', '.join(['i64'] * 8) + ')']
    lines.append(LARGE)
    funcs.append("large_frame")
    cases.append(("large_frame", 37, 9, 277, 231))
    for size in PRESSURES:
        name = f"pressure_{size}"
        funcs.append(name)
        lines.extend(pressure_ir(size))
        for seed in (0, MASK, SALT, 0x1234):
            for rounds in (0, 1, 2, 7, 19, 32):
                cases.append((name, seed, rounds, *pressure_oracle(size, seed, rounds)))
    for width in WIDTHS:
        top = 1 << (width - 1)
        operands = sorted({0, 1, top - 1, top, 2 * top - 1, (2 * top - 1) // 3})
        for kind in KINDS:
            name = f"{kind}_{width}"
            funcs.append(name)
            lines.extend(overflow_ir(kind, width))
            for a in operands:
                for b in operands:
                    cases.append((name, a, b, *overflow_oracle(kind, width, a, b)))
    ir.write_text("\n".join(lines), encoding="utf-8")
    c = [HARNESS, *(f"extern struct Pair {f}(uint64_t, uint64_t);" for f in funcs)]
    c.append("static const struct Check cases[] = {")
    for name, *numbers in cases:
        values = ", ".join(f"UINT64_C({n})" for n in numbers)
        c.append(f'  {{{name}, "{name}", {values}}},')
    harness.write_text("\n".join([*c, "};", CHECK]), encoding="utf-8")
    return len(cases)


def main():
    native, llvm, cc = linux_tools()
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        ir, harness = base / "pressure.ll", base / "main.c"
        count = generate(ir, harness)
        run(*cc, "-std=c11", "-O2", "-c", harness, "-o", base / "main.o")
        for backend, level, suffix in [(llvm, 2, "o"), (native, 0, "o"),
                                       (native, 1, "o"), (native, 2, "o"),
                                       (native, 3, "o"), (native, 3, "s")]:
            product = base / f"pressure.{suffix}"
            compile_ir(backend, ir, product, level)
            run(*cc, "-no-pie", base / "main.o", product, "-o", base / "app")
            # Set only the test child's stack bound, not the build process.
            run("sh", "-c", 'ulimit -s 1024 && exec "$1"', "nova-test", base / "app")
            print(f"{backend.name} O{level} .{suffix}: {count} pressure/overflow checks passed")


if __name__ == "__main__":
    main()
