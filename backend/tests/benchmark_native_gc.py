"""Cycle stress against the production Runtime; compare auto GC and deferred GC.

Usage: python3 backend/tests/benchmark_native_gc.py BACKEND RUNTIME_ARCHIVE [CXX]
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary, runtime = map(lambda x: Path(x).resolve(), sys.argv[1:3])
cxx = sys.argv[3] if len(sys.argv) > 3 else "c++"
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    fixture = Path(__file__).with_name("native_gc_stress.ll")
    obj, harness, exe = root / "cycles.o", root / "stats.cpp", root / "cycles"
    harness.write_text(
        '#include <cstdio>\nextern "C" int emit_stats(const char *f,unsigned long a,'
        'unsigned long b,unsigned long c){return std::printf(f,a,b,c);}\n')
    subprocess.run([binary, "-i", fixture, "-o", obj, "--opt", "2"], check=True, timeout=30)
    subprocess.run([cxx, "-no-pie", harness, obj, runtime, "-o", exe],
                   check=True, timeout=30)
    report = {}
    for mode, threshold in (("automatic", 4194304), ("deferred", 1 << 40)):
        p = subprocess.run([exe], env=dict(os.environ, NOVA_GC_THRESHOLD=str(threshold)),
                           text=True, capture_output=True, check=True, timeout=60)
        before, after, count = map(int, p.stdout.split())
        report[mode] = {"managed_bytes_before_forced_collection": before,
                        "managed_bytes_after_forced_collection": after,
                        "collections_including_final": count}
    assert report["deferred"]["managed_bytes_before_forced_collection"] == 76_800_000
    assert report["automatic"]["managed_bytes_before_forced_collection"] < 4_194_304
    assert all(row["managed_bytes_after_forced_collection"] == 0 for row in report.values())
    print(json.dumps(report, indent=2))
