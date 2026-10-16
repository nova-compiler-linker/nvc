#!/bin/sh
set -eu

root_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root_dir"
target=${1:-nvc-mem2reg-demo}
if [ "$#" -gt 0 ]; then shift; fi
case "$target" in
  nvc-ir-demo|nvc-mem2reg-demo|nvc-pass-demo|nvc-ir-tests|nvc-pass-tests|nvc-optimization-tests|nvc-lower-demo|nvc-lowering-tests|nvc-middle-bench) ;;
  *) echo 'Expected a middle-end demo or test executable' >&2; exit 2 ;;
esac

# Prefer the matching Homebrew debugger; LLDB is a separate formula.
if [ -n "${LLDB:-}" ]; then
  debugger=$LLDB
elif [ -n "${NVC_LLVM_ROOT:-}" ] && [ -x "$NVC_LLVM_ROOT/bin/lldb" ]; then
  debugger=$NVC_LLVM_ROOT/bin/lldb
elif [ -x /opt/homebrew/opt/lldb/bin/lldb ]; then
  debugger=/opt/homebrew/opt/lldb/bin/lldb
elif [ -x /usr/local/opt/lldb/bin/lldb ]; then
  debugger=/usr/local/opt/lldb/bin/lldb
else
  debugger=lldb
fi

cmake --preset clang-debug
cmake --build --preset clang-debug --target "$target" --parallel
exec "$debugger" -- "build/clang-debug/$target" "$@"
