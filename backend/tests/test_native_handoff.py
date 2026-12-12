#!/usr/bin/env python3
"""Check the file handoff on both engines, including byte-exact validation."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


TRIPLE = "x86_64-unknown-linux-gnu"
LAYOUT = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128"


def fingerprint(data):
    fnv = 0xCBF29CE484222325
    for byte in data:
        fnv = ((fnv ^ byte) * 0x100000001B3) % (1 << 64)
    return f"{fnv:016x}"


def verify_backend(executable):
    with tempfile.TemporaryDirectory(prefix="nova-backend-handoff-") as d:
        path = Path(d)
        data = b"define i32 @f() { ret i32 42 }\n"
        source, target = path / "unit.ll", path / "unit.o"
        driver_sidecar, other_sidecar = path / "unit.manifest.json", path / "unit.ll.json"
        good = dict(schema=1, llvm_ir_version=18, target=TRIPLE,
                    data_layout="", runtime_abi="nova-runtime-v1",
                    ir_fingerprint_fnv1a64=fingerprint(data))
        source.write_bytes(data)
        sentinel = b"existing ELF placeholder"
        invocations = 0

        def check(*options, reason=None, dst=target):
            nonlocal invocations
            if dst == target:
                target.write_bytes(sentinel)
            cmd = [executable, "-i", str(source), "-o", str(dst), *options]
            proc = subprocess.run(cmd, text=True, capture_output=True, timeout=30, check=False)
            if reason is not None:
                if proc.returncode == 0 or reason not in proc.stderr:
                    raise AssertionError(f"{cmd!r}: expected {reason!r}, got {proc!r}")
                if dst == target and target.read_bytes() != sentinel:
                    raise AssertionError(f"{cmd!r}: failed handoff changed existing output")
            elif proc.returncode or not target.read_bytes().startswith(b"\x7fELF"):
                raise AssertionError(f"{cmd!r}: expected ELF, got {proc!r}")
            if list(path.glob("unit.o.tmp-*")):
                raise AssertionError("a temporary output leaked")
            invocations += 1

        check("--require-manifest", reason="manifest is required")
        check()
        driver_sidecar.write_text(json.dumps(good), encoding="utf-8")
        check("--require-manifest")
        if "native" in Path(executable).name:
            driver_sidecar.write_text(json.dumps({**good, "data_layout": LAYOUT}),
                                      encoding="utf-8")
            check("--require-manifest")
            variant = LAYOUT.replace("i64:64-", "i64:64-i128:128-")
            explicit_data = f'target datalayout = "{variant}"\n'.encode() + data
            source.write_bytes(explicit_data)
            changed = {**good, "ir_fingerprint_fnv1a64": fingerprint(explicit_data)}
            driver_sidecar.write_text(json.dumps({**changed, "data_layout": variant}),
                                      encoding="utf-8")
            check("--require-manifest")
            driver_sidecar.write_text(json.dumps({**changed, "data_layout": LAYOUT}),
                                      encoding="utf-8")
            check(reason="LLVM module DataLayout disagrees")
            source.write_bytes(data)
            driver_sidecar.write_text(json.dumps(good), encoding="utf-8")
        source.write_bytes(data.replace(b"\n", b"\r\n"))
        check(reason="does not match manifest")
        source.write_bytes(data)
        other_sidecar.write_text("{}", encoding="utf-8")
        check(reason="ambiguous IR manifests")
        check("--manifest", str(driver_sidecar), "--require-manifest")
        check("--manifest", str(other_sidecar), reason="unsupported manifest")
        check("--manifest", str(driver_sidecar), "--fingerprint", "0000000000000000",
              reason="conflicts with input options")
        filename = driver_sidecar.read_bytes()
        check("--manifest", str(driver_sidecar), dst=driver_sidecar,
              reason="must not overwrite the manifest")
        if driver_sidecar.read_bytes() != filename:
            raise AssertionError("manifest was overwritten")
        other_sidecar.unlink()
        driver_sidecar.write_text(json.dumps({**good, "data_layout": "e"}), encoding="utf-8")
        check(reason="DataLayout disagrees")
        driver_sidecar.write_text("[", encoding="utf-8")
        check(reason="malformed manifest")
        print(f"{Path(executable).name}: {invocations} handoff cases passed")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_native_handoff.py BACKEND [BACKEND...]")
    for backend in sys.argv[1:]:
        verify_backend(backend)
