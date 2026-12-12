"""Process helpers for native Linux execution tests. Never shell-expand input."""

import os
from pathlib import Path
import platform
import shlex
import subprocess
import sys


def linux_tools():
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        print("requires a Linux x86-64 host", file=sys.stderr)
        raise SystemExit(77)
    if len(sys.argv) < 3:
        raise SystemExit("usage: TEST NATIVE_BACKEND LLVM_BACKEND [test options]")
    native, llvm = (Path(arg).resolve(strict=True) for arg in sys.argv[1:3])
    del sys.argv[1:3]
    cc = shlex.split(os.environ.get("CC", "cc"))
    if not cc or native.samefile(llvm):
        raise SystemExit("expected a C compiler and two distinct backend binaries")
    return native, llvm, cc


def run(*args, reject=False, timeout=30):
    command = [str(arg) for arg in args]
    result = subprocess.run(command, capture_output=True, text=True, timeout=timeout)
    # A signal or compiler crash is never a successful diagnostic.
    ok = result.returncode in (1, 2) if reject else result.returncode == 0
    if not ok or (reject and not result.stderr.strip()):
        raise AssertionError(
            f"unexpected status {result.returncode} for {shlex.join(command)}\n"
            f"stdout: {result.stdout}\nstderr: {result.stderr}")
    return result


def compile_ir(backend, source, output, level):
    kind = "asm" if output.suffix == ".s" else "obj"
    run(backend, "-i", source, "-o", output, "--emit", kind, "--opt", level,
        "--reloc-model", "static")
    if not output.is_file() or not output.stat().st_size:
        raise AssertionError(f"no {kind} emitted: {output}")
