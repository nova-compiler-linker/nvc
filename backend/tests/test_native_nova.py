#!/usr/bin/env python3
"""Exercise real Nova source and Runtime through NVC, binder and NVLD.

The SDK and Runtime interface are explicit inputs. See tests/e2e/make_sdk.py
at the NVC repository root. No fixture Runtime or system-linker substitute is
used. This suite must be run on GNU/Linux x86-64.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

# Expectations describe the programs, not output sampled from another backend.
CASES = {
    "array_pressure": (91, ""),
    "async_roots": (130, "sum=130\n"),
    "descriptor": (15, "actual boundary\n"),
}
PASSES = ("mem2reg", "instcombine", "simplifycfg", "strip-dead-prototypes",
          "globaldce", "verify")
ELF_EXEC_64_LE = bytes.fromhex("7f454c46020101")
TRIPLE = "x86_64-unknown-linux-gnu"


def run(command, *, env=None):
    return subprocess.run(command, env=env, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=90, check=False)


def mixed_wrapper(directory, entry_backend, library_backend):
    """Route actual NVC module units, not hand-written replacement objects."""
    directory = Path(directory)
    prefix = f"{entry_backend}-{library_backend}".encode()
    # The paths differ but labels in the wrapper filename need not expose them.
    output = directory / ("mixed-" + hashlib.sha256(prefix).hexdigest()[:12])
    trace = output.with_suffix(".trace")
    output.write_text(
        f"""#!{sys.executable}
import os, pathlib, re, sys
flags = sys.argv[1:]
source = pathlib.Path(flags[flags.index("--input") + 1]).read_text(encoding="utf-8")
entry = re.search(r'^define +i32 +@"?main"?\\(', source, re.M)
with open({str(trace)!r}, "a", encoding="utf-8") as log:
    log.write(("entry" if entry else "library") + "\\n")
backend = {str(entry_backend)!r} if entry else {str(library_backend)!r}
os.execv(backend, [backend, *flags])
""", encoding="utf-8")
    output.chmod(0o700)
    return str(output), trace


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("nvc", "backend", "nvld-bin", "sdk", "runtime-interface"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--backend-opt", choices=("0", "1", "2", "3"), default="2")
    parser.add_argument("--peer-backend", type=Path,
                        help="test a real cross-module package with both engine directions")
    args = parser.parse_args()
    if platform.system() != "Linux" or platform.machine() not in ("x86_64", "AMD64"):
        parser.error("an x86-64 Linux execution environment is required")
    exe = [str(x.resolve(strict=True)) for x in (args.nvc, args.backend)]
    binder = (args.nvld_bin / "nvld-object-bind").resolve(strict=True)
    nvld = (args.nvld_bin / "nvld-compiler-link").resolve(strict=True)
    source = Path(__file__).resolve().with_name("nova_native")
    env = dict(os.environ, NOVA_GC_THRESHOLD="1")
    for key in ("NOVA_GC_ALLOCATION_BUDGET",):
        env.pop(key, None)
    count = 0
    with tempfile.TemporaryDirectory(prefix="nova-real-backend-") as directory:
        mixed = []
        if args.peer_backend:
            peer = str(args.peer_backend.resolve(strict=True))
            mixed = [
                ("native-entry", mixed_wrapper(directory, exe[1], peer)),
                ("peer-entry", mixed_wrapper(directory, peer, exe[1])),
            ]
        for name, (status, stdout) in CASES.items():
            sources = sorted((source / name).glob("*.nova"))
            if not sources:
                raise RuntimeError(f"missing fixture: {name}")
            modes = [("plain", exe[1], (), None),
                     ("middle-opt", exe[1], PASSES, None)]
            if name == "descriptor":
                for group, (backend, trace) in mixed:
                    modes.extend([(group + "-plain", backend, (), trace),
                                  (group + "-middle-opt", backend, PASSES, trace)])
            for variant, backend, passes, trace in modes:
                if trace is not None:
                    trace.unlink(missing_ok=True)
                output = Path(directory) / f"{name}-{variant}"
                command = [
                    exe[0], "--emit=exe", "--target", TRIPLE,
                    "--package", "acceptance", "--abi-package-origin", "local:acceptance",
                    "--abi-package-version", "1.0.0", "--backend", backend,
                    "--backend-opt", args.backend_opt,
                    "--nvld-object-bind", str(binder), "--nvld-compiler-link", str(nvld),
                    "--sdk", str(args.sdk.resolve(strict=True)),
                    "--runtime-interface", str(args.runtime_interface.resolve(strict=True)),
                    "-o", str(output),
                ]
                for flag in passes:
                    command.extend(("--pass", flag))
                compiled = run(command + [str(p) for p in sources])
                label = f"{name}/{variant}"
                if compiled.returncode or not output.is_file():
                    raise RuntimeError(f"{label}: compile/link {compiled.returncode}\n"
                                       f"{compiled.stdout}\n{compiled.stderr}")
                if trace is not None and (not trace.exists() or
                        sorted(trace.read_text(encoding="utf-8").splitlines()) != ["entry", "library"]):
                    raise RuntimeError(f"{label}: did not compile one unit through each engine")
                if json.loads(compiled.stdout).get("status") != "ok":
                    raise RuntimeError(f"{label}: NVLD did not report success")
                with output.open("rb") as f:
                    header = f.read(20)
                if not header.startswith(ELF_EXEC_64_LE) or header[16:20] != b"\x02\0\x3e\0":
                    raise RuntimeError(f"{label}: expected x86-64 ELF executable")
                proc = run([str(output)], env=env)
                if (proc.returncode, proc.stdout, proc.stderr) != (status, stdout, ""):
                    raise RuntimeError(f"{label}: expected {(status, stdout, '')!r}; "
                                       f"got {(proc.returncode, proc.stdout, proc.stderr)!r}")
                count += 1
                print(f"PASS {label}: exit={status}, stdout={stdout!r}, GC threshold=1")
    print(f"PASS {count} real Nova + Runtime + NVLD executions")


if __name__ == "__main__":
    main()
