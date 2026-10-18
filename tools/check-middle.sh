#!/bin/sh
set -eu

root_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/nvc-middle.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM
cd "$root_dir"
if [ -n "${CXX:-}" ]; then
  cxx=$CXX
elif [ -n "${NVC_LLVM_ROOT:-}" ]; then
  cxx=$NVC_LLVM_ROOT/bin/clang++
elif [ -x /opt/homebrew/opt/llvm/bin/clang++ ]; then
  cxx=/opt/homebrew/opt/llvm/bin/clang++
elif [ -x /usr/local/opt/llvm/bin/clang++ ]; then
  cxx=/usr/local/opt/llvm/bin/clang++
else
  cxx=clang++
fi

case "${NVC_SANITIZE:-0}" in
  0) set -- ;;
  1) set -- -fsanitize=address,undefined -fno-omit-frame-pointer ;;
  *) echo 'NVC_SANITIZE must be 0 or 1' >&2; exit 2 ;;
esac

for source in lib/ir/*.cpp lib/middle/*.cpp; do
  object_name=$(basename "$(dirname "$source")")-$(basename "$source" .cpp)
  "$cxx" -std=c++17 -Wall -Wextra -Werror -pedantic "$@" -I include \
    -c "$source" -o "$build_dir/$object_name.o"
done

build_program() {
  program_source=$1
  program_name=$2
  shift 2
  "$cxx" -std=c++17 -Wall -Wextra -Werror -pedantic "$@" -I include \
    "$program_source" "$build_dir"/*.o -o "$build_dir/$program_name"
}

build_program tests/middle/ir_test.cpp ir-tests "$@"
"$build_dir/ir-tests"
build_program tests/middle/pass_test.cpp pass-tests "$@"
"$build_dir/pass-tests"
build_program tests/middle/optimization_test.cpp optimization-tests "$@"
"$build_dir/optimization-tests"
build_program tools/ir_demo.cpp ir-demo "$@"
"$build_dir/ir-demo" > "$build_dir/demo.ll"
build_program tools/mem2reg_demo.cpp mem2reg-demo "$@"
"$build_dir/mem2reg-demo" --before > "$build_dir/memory.ll"
"$build_dir/mem2reg-demo" > "$build_dir/ssa.ll"
build_program tools/pass_demo.cpp pass-demo "$@"
"$build_dir/pass-demo" > "$build_dir/pipeline.ll" 2> "$build_dir/pipeline.log"
"$build_dir/pass-demo" --list-passes > "$build_dir/passes.txt"
test "$(wc -l < "$build_dir/passes.txt")" -eq 36
echo 'IR and mem2reg demos generated and verified'
echo 'All 36 registered passes and the integration demo verified'
