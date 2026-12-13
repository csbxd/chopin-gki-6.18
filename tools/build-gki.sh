#!/usr/bin/env bash
# Build the locked Google kernel independently of any phone experiments.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "${1:?usage: build-gki.sh PATH_TO_WORKSPACE [dist-dir]}"
dist=$(realpath -m "${2:-$PWD/out/chopin-base}")
while read -r mode type sha path; do
  case "$path" in prebuilts/fuchsia_sdk|prebuilts/vmm|test/ltp|u-boot) continue;; esac
  actual=$(git -C "$path" rev-parse HEAD)
  if [ "$actual" != "$sha" ]; then echo "mismatch $path $actual, expected $sha" >&2; exit 1; fi
done < "$root/upstream/superproject.lock"
git -C common diff --exit-code HEAD --quiet
test -x prebuilts/clang/host/linux-x86/clang-r596125/bin/clang
test -x prebuilts/rust-toolchain/linux-x86/1.91.1.p4/bin/rustc
mkdir -p "$dist"
tools/bazel run --jobs="${JOBS:-16}" //common:kernel_aarch64_dist -- --destdir="$dist"
cd "$dist"
test -s Image
test -s vmlinux
test -s Module.symvers
sha256sum Image vmlinux Module.symvers > core.sha256
