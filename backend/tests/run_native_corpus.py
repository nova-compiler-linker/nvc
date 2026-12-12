#!/usr/bin/env python3
"""Run NVC's source corpus through the actual native backend and NVLD."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("nvc", "backend", "nvld-bin", "sdk", "runtime-interface", "output"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--levels", choices=("0", "1", "2", "3"), nargs="+",
                        default=("0", "1", "2", "3"))
    parser.add_argument("--jobs-per-level", type=int, default=2)
    parser.add_argument("--scale", type=int, default=3)
    parser.add_argument("--seed", type=int, default=20261209)
    args = parser.parse_args()
    if not 1 <= args.jobs_per_level <= 32 or not 1 <= args.scale <= 10:
        parser.error("jobs per level must be 1..32; scale must be 1..10")
    if len(set(args.levels)) != len(args.levels):
        parser.error("optimization levels must be unique")
    nvc, backend, nvld, sdk, runtime = (
        p.resolve(strict=True) for p in
        (args.nvc, args.backend, args.nvld_bin, args.sdk, args.runtime_interface)
    )
    e2e = Path(__file__).resolve().parents[2] / "tests" / "e2e"
    output = args.output.resolve()
    if output.exists():
        parser.error("choose a new output directory to preserve existing results")
    output.mkdir(parents=True)
    corpus = output / "corpus"
    subprocess.run(
        [sys.executable, str(e2e / "generate_e2e.py"), "--output", str(corpus),
         "--scale", str(args.scale), "--seed", str(args.seed)],
        check=True,
    )

    # run_e2e.py selects a backend but does not expose the driver option for
    # its codegen level. Forward it without changing the front/middle driver.
    driver = output / "nvc-codegen-opt"
    driver.write_text(
        "#!/bin/sh\nexec \"$NVA_NVC\" --backend-opt \"$NVA_BACKEND_OPT\" \"$@\"\n",
        encoding="utf-8")
    driver.chmod(0o700)

    def run_level(level):
        argv = [sys.executable, str(e2e / "run_e2e.py"),
                "--corpus", str(corpus), "--nvc", str(driver),
                "--backend", str(backend), "--nvld-bin", str(nvld),
                "--sdk", str(sdk), "--runtime-interface", str(runtime),
                "--workdir", str(output / ("work-O" + level)),
                "--report", str(output / ("O" + level)),
                "--jobs", str(args.jobs_per_level), "--optimize-every", "1"]
        env = dict(os.environ, NOVA_GC_THRESHOLD="1",
                   NVA_NVC=str(nvc), NVA_BACKEND_OPT=level)
        logfile = output / ("O" + level + ".log")
        with logfile.open("w", encoding="utf-8") as log:
            proc = subprocess.run(argv, env=env, stdout=log, stderr=subprocess.STDOUT,
                                  check=False)
        return level, proc.returncode, logfile.read_text(encoding="utf-8")

    with ThreadPoolExecutor(max_workers=len(args.levels)) as pool:
        failed = False
        for level, status, log in pool.map(run_level, args.levels):
            print(f"O{level}: {'PASS' if status == 0 else 'FAIL'}\n{log}", end="")
            failed |= status != 0
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
