"""Link backend-generated ELF against the real Nova Runtime, not a substitute."""

import os
from pathlib import Path
import platform
import signal
import subprocess
import sys
import tempfile


def main():
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        return 77
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    native, llvm, cxx, runtime = (Path(p).absolute() for p in sys.argv[1:])
    root = Path(__file__).resolve().parent
    env = dict(os.environ, NOVA_GC_THRESHOLD="1")
    env.pop("NOVA_GC_ALLOCATION_BUDGET", None)
    with tempfile.TemporaryDirectory() as temp:
        obj, exe = Path(temp) / "gc.o", Path(temp) / "gc"
        modes = [(llvm, "0"), (llvm, "2")]
        modes.extend((native, str(opt)) for opt in range(4))
        for backend, opt in modes:
            for name in ("native_gc.ll", "native_contract/root_slots.ll"):
                subprocess.run([backend, "-i", root / name, "-o", obj, "--opt", opt],
                               check=True, timeout=25)
                subprocess.run([cxx, "-no-pie", obj, runtime, "-o", exe],
                               check=True, timeout=25)
                subprocess.run([exe], env=env, check=True, timeout=10)
                if name == "native_gc.ll":
                    bad = subprocess.run([exe, "expired"], env=env, text=True,
                                         capture_output=True, timeout=10)
                    if (bad.returncode not in (-signal.SIGABRT, 128 + signal.SIGABRT)
                            or "NOVA-R-DANGLING-REFERENCE" not in bad.stderr):
                        raise AssertionError((backend, opt, bad.returncode, bad.stderr))
                print(f"{backend.name} O{opt}: {name} passed (NOVA_GC_THRESHOLD=1)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
