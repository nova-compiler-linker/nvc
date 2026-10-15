#!/bin/sh
set -eu

root_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/nvc-middle.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM
cd "$root_dir"
cxx=${CXX:-c++}

case "${NVC_SANITIZE:-0}" in
  0) set -- ;;
  1) set -- -fsanitize=address,undefined -fno-omit-frame-pointer ;;
  *) echo 'NVC_SANITIZE must be 0 or 1' >&2; exit 2 ;;
esac

"$cxx" -std=c++17 -Wall -Wextra -Werror -pedantic "$@" -I include \
  lib/ir/IR.cpp lib/ir/Verifier.cpp lib/ir/Printer.cpp tests/middle/ir_test.cpp \
  -o "$build_dir/ir-tests"
"$build_dir/ir-tests"

"$cxx" -std=c++17 -Wall -Wextra -Werror -pedantic "$@" -I include \
  lib/ir/IR.cpp lib/ir/Verifier.cpp lib/ir/Printer.cpp tools/ir_demo.cpp \
  -o "$build_dir/ir-demo"
"$build_dir/ir-demo" > "$build_dir/demo.ll"
echo 'IR demo generated and verified'
