#!/bin/sh
# Reproducible acceptance and timing of real Nova source -> LLVM-18 assembly.
# Installs nothing. Select a versioned LLVM-18 prefix explicitly.
set -eu
project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ -z "${NVC_LLVM18_ROOT:-}" ]; then
  echo 'Set NVC_LLVM18_ROOT to an LLVM 18 installation containing the X86 target.' >&2
  exit 2
fi
llvm_bin="$NVC_LLVM18_ROOT/bin"
backend_dir="$project_root/build/backend-llvm18"
cmake -S "$project_root/backend" -B "$backend_dir" \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DCMAKE_CXX_COMPILER="${NVC_HOST_CLANG:-clang++}" \
  -DLLVM_CONFIG_EXECUTABLE="$llvm_bin/llvm-config"
cmake --build "$backend_dir" --parallel "${NVC_BUILD_JOBS:-4}"
cd "$project_root"
cmake --preset clang-release -DNVC_BUILD_FRONTEND=ON -DNVC_BUILD_MIDDLE=ON \
  -DNVC_BUILD_BACKEND=OFF -DNVC_ENABLE_DELIVERY_TESTS=ON \
  -DNVC_BACKEND_EXECUTABLE="$backend_dir/nova-llvm-backend" \
  -DNVC_LLVM_AS="$llvm_bin/llvm-as"
cmake --build --preset clang-release --parallel "${NVC_BUILD_JOBS:-4}"
# Backend corpus checks only generate target artifacts and work across hosts.
ctest --test-dir "$backend_dir" -R '^nova-backend-upstream-llvm18$' --output-on-failure
ctest --preset clang-release --output-on-failure
python3 benchmarks/run.py --compiler build/clang-release/nvc \
  --backend "$backend_dir/nova-llvm-backend" --llvm-bin "$llvm_bin" \
  --host-clang "${NVC_HOST_CLANG:-clang++}" --output build/benchmark-end-to-end "$@"
