#!/usr/bin/env bash
set -euo pipefail
# Host compiler and LLVM-18 code generator are separate dependencies.
curl --fail --silent --show-error --retry 3 https://apt.llvm.org/llvm-snapshot.gpg.key -o /tmp/nvc-llvm-key.asc
gpg --dearmor < /tmp/nvc-llvm-key.asc > /tmp/nvc-llvm-key.gpg
sudo install -m 644 /tmp/nvc-llvm-key.gpg /usr/share/keyrings/nvc-llvm.gpg
echo 'deb [signed-by=/usr/share/keyrings/nvc-llvm.gpg] https://apt.llvm.org/noble/ llvm-toolchain-noble-22 main' | sudo tee /etc/apt/sources.list.d/nvc-llvm.list
sudo apt-get update
sudo apt-get install -y clang-22 libclang-rt-22-dev clang-18 llvm-18-dev lld-18 ninja-build
sudo ln -sf /usr/bin/ld.lld-18 /usr/local/bin/ld.lld
for tool in clang++-22 clang-18 llc-18 llvm-nm-18 llvm-readobj-18 llvm-config-18 ld.lld; do command -v "$tool"; done
clang++-22 --version
llvm-config-18 --version
