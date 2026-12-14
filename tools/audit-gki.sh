#!/usr/bin/env bash
# Offline verification. Use the original unstripped artifacts for both builds.
set -euo pipefail
umask 077
if [[ $# != 4 ]]; then
    echo 'Usage: audit-gki.sh KLEAF_ROOT BASE_DIST HOST_DIST NEW_REPORT_DIR' >&2
    exit 2
fi
tools=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath -e "$1")
base=$(realpath -e "$2")
dist=$(realpath -e "$3")
out=$(realpath -m "$4")
bin=$kernel/prebuilts/kernel-build-tools/linux_musl-x86/bin
mkdir "$out"
[[ $(git -C "$kernel/common" rev-parse HEAD) == 3a182c7628ca5d85d08438b5772e0033a5a6b35a ]]
git -C "$kernel/common" diff --quiet HEAD -- gki/aarch64
python3 "$tools/kmi-check.py" "$base" "$dist" >"$out/kmi.json"
python3 "$tools/verify-layout.py" "$base/vmlinux" "$dist/vmlinux" >"$out/layout.json"
extract() {
    local source=$1 target=$2
    mkdir "$target"
    (cd "$source" && sha256sum -c --quiet core.sha256)
    tar xzf "$source/unstripped_modules.tar.gz" --no-same-owner -C "$target"
    "$bin/stg" --files '*.h' --output "$target/full.stg" --elf "$source/vmlinux" "$target"/unstripped/*.ko
    "$bin/stg" --symbols ":$base/abi_symbollist" --output "$target/abi.stg" --stg "$target/full.stg"
}
extract "$base" "$out/base"
"$bin/stgdiff" --stg "$kernel/common/gki/aarch64/abi.stg" "$out/base/abi.stg" \
    --format small --output "$out/reference.diff"
extract "$dist" "$out/host"
rc=0
"$bin/stgdiff" --stg "$out/base/abi.stg" "$out/host/abi.stg" \
    --format small --output "$out/host.diff" || rc=$?
[[ $rc == 0 || $rc == 4 ]] || exit "$rc"
# Keep the full structural comparison. Reviewed use of two reserves and one
# alignment gap still appears in stgdiff. Never suppress symbol CRC changes.
cat "$out/host.diff"
if [[ $rc == 4 ]]; then
    reference="$tools/../test/gki-layout.diff"
    if grep -qx CONFIG_FB_SIMPLE=y "$dist/kernel_aarch64_dot_config"; then
        reference="$tools/../test/gki-direct.diff"
    fi
    diff -u "$reference" <(sed '${/^$/d;}' "$out/host.diff")
fi
