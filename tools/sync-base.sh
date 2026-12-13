#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
base=$(realpath -m "${1:?usage: sync-base.sh WORKSPACE_PARENT}")
if [ ! -d "$base/kernel/.repo" ]; then
  bash "$root/upstream/init-pinned.sh" "$base"
fi
cd "$base/kernel"
export PATH="$PWD/.repo/repo:$PATH"
git -C .repo/manifests config repo.depth 1
mapfile -t projects < <(repo list -a -p | grep -vE '^(prebuilts/(fuchsia_sdk|vmm|clang/host/linux-x86|rust-toolchain/linux-x86|ndk-r27)|test/ltp|u-boot)$')
test "${#projects[@]}" -eq 51
repo sync -c -j"${SYNC_JOBS:-8}" --no-tags --no-clone-bundle "${projects[@]}"
python3 "$root/tools/toolchains.py" "$PWD"
