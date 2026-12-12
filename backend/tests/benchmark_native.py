"""Compare three backends on real Nova source; verify results before timing.

Example:
  python3 backend/tests/benchmark_native.py --nvc build/nvc --native build/backend/nova-native-backend \
    --llvm build/backend/nova-llvm-backend --runtime build/runtime/libnova_runtime.a
"""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import time


def run(cmd):
    p = subprocess.run(cmd, text=True, capture_output=True, timeout=120)
    if p.returncode:
        raise RuntimeError(f"{cmd} exited {p.returncode}: {p.stderr[-2000:]}")
    return p.stdout


def main():
    a = argparse.ArgumentParser()
    for field in ("nvc", "native", "llvm", "runtime"):
        a.add_argument(f"--{field}", required=True, type=lambda x: Path(x).resolve())
    a.add_argument("--cxx", default="c++")
    a.add_argument("--objdump", default="objdump")
    a.add_argument("--samples", type=int, default=7)
    a.add_argument("--repeats", type=int, default=250_000)
    cfg = a.parse_args()
    if cfg.samples < 1 or cfg.repeats < 1 or cfg.repeats > 10_000_000:
        a.error("use positive sample counts and at most 10 million iterations")
    root = Path(__file__).resolve().parents[2]
    spec = importlib.util.spec_from_file_location("nova_kernels", root / "benchmarks/kernels.py")
    kernels = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(kernels)
    report = {}
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        for name in kernels.NAMES:
            source = work / f"{name}.nova"
            ir = source.with_suffix(".ll")
            source.write_text(kernels.source(name, 24))
            run([cfg.nvc, "--target", "x86_64-unknown-linux-gnu", "--pass", "mem2reg",
                 "--pass", "instcombine", "--pass", "simplifycfg", "-o", ir, source])
            manifest = json.loads(Path(str(ir) + ".json").read_text())
            entry = next(s["symbol"] for s in manifest["exports"] if "entry" in s["symbol"])
            harness = work / "harness.cpp"
            harness.write_text(f'''
#include <chrono>
#include <cstdint>
#include <cstdio>
extern "C" int entry(int) __asm__("{entry}");
int expected(int n) {{ {kernels.reference(name,24)} }}
std::int64_t loop(bool measure) {{
  std::int64_t sum=0;
  for(unsigned i=0;i<{cfg.repeats};++i) {{
    int n=int(i%97);
    sum += measure ? entry(n) : expected(n);
  }}
  return sum;
}}
int main() {{
  for(int n=0;n<97;++n) if(entry(n)!=expected(n)) return 1;
  const auto reference=loop(false);
  auto start=std::chrono::steady_clock::now();
  const auto result=loop(true);
  auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now()-start).count();
  if(result!=reference) return 2;
  std::printf("%lld\\n",(long long)ns);
}}
''')
            all_modes = {}
            for tag, backend, opt in (("native-O0",cfg.native,"0"),("native-O2",cfg.native,"2"),
                                      ("llvm-O2",cfg.llvm,"2")):
                obj, exe = work / f"{tag}.o", work / tag
                cmd = [backend, "-i", ir, "-o", obj, "--opt", opt]
                compile_ms = []
                for sample in range(cfg.samples+2):
                    t = time.perf_counter_ns()
                    run(cmd)
                    if sample >= 2:
                        compile_ms.append((time.perf_counter_ns()-t)/1e6)
                run([cfg.cxx, "-O2", "-no-pie", harness, obj, cfg.runtime, "-o", exe])
                ns = [int(run([exe])) for _ in range(cfg.samples+2)][2:]
                disasm = run([cfg.objdump, "-d", "-w", obj])
                insns = re.findall(r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*(\S+)",
                                   disasm, re.M)
                all_modes[tag] = {
                    "object_bytes": obj.stat().st_size,
                    "instructions": len(insns),
                    "jump_instructions": sum(m.startswith("j") for m in insns),
                    "backend_median_ms": round(statistics.median(compile_ms), 3),
                    "runtime_median_ns_per_call": round(statistics.median(ns)/cfg.repeats, 3),
                }
            report[name] = all_modes
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
