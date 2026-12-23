#!/usr/bin/env bash
# Repackage the verified guest-only fix. Never copy a library into a different ROM.
set -euo pipefail
umask 077
source_dir=$(cd "$(dirname "$0")/../chopin/ccodec" && pwd)
lib=${1:?provide the rebuilt libsfplugin_ccodec.so}
output=$(realpath -m "${2:?provide a new module zip path}")
[[ $output == *.zip && ! -e $output && ! -L $output ]]
[[ $(sha256sum "$lib" | cut -d' ' -f1) == 72cd1ece60227d66db04380975c27def9f663d463f7a34a90f7f2ce9af25bf78 ]]
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
install -m 0755 "$source_dir"/{post-fs-data,boot-completed}.sh "$stage/"
install -m 0644 "$source_dir/module.prop" "$stage/"
install -m 0644 "$lib" "$stage/libsfplugin_ccodec.so"
cd "$stage"
python3 "$source_dir/build-pool.py" pool
touch skip_mount
sha256sum libsfplugin_ccodec.so pool/* >release.sha256
zip -q "$output" module.prop post-fs-data.sh boot-completed.sh libsfplugin_ccodec.so skip_mount release.sha256 pool/*
