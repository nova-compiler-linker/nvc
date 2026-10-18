#!/bin/sh
# Build an unchanged snapshot of the backend branch in an ignored directory.
set -eu
project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
backend_ref=${1:-origin/feat/llvm-x86_64-linux-backend}
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo 'The current backend initializes the native target and requires an x86-64 Linux build host.' >&2
  exit 2
fi
backend_commit=$(git -C "$project_root" rev-parse --verify --end-of-options "$backend_ref^{commit}")
snapshot_dir="$project_root/build/backend-source/$backend_commit"
if [ ! -f "$snapshot_dir/backend/CMakeLists.txt" ]; then
  mkdir -p "$snapshot_dir"
  git -C "$project_root" archive --format=tar "$backend_commit" backend > "$snapshot_dir/source.tar"
  tar -xf "$snapshot_dir/source.tar" -C "$snapshot_dir"
  rm "$snapshot_dir/source.tar"
fi
cmake -S "$snapshot_dir/backend" -B "$project_root/build/backend-llvm18" \
  -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE="${LLVM_CONFIG_EXECUTABLE:-llvm-config-18}"
cmake --build "$project_root/build/backend-llvm18" --parallel
