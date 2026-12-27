#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Round-trip generated frames through the non-secure MTK AVC codecs.
set -euo pipefail
serial=${1:?usage: test-codec.sh ADB_SERIAL}
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}
tools=${ANDROID_BUILD_TOOLS:-37.0.0}
platform=${ANDROID_API_LEVEL:-36}
android_jar="$sdk/platforms/android-$platform/android.jar"
source_dir=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
remote=
cleanup() {
    if [[ "$remote" =~ ^/data/local/tmp/chopin-avc\.[a-zA-Z0-9]{8}$ ]]; then
        timeout 8 adb -s "$serial" shell "rm -f $remote/codec.jar && rmdir $remote" || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT
test "$(adb -s "$serial" shell getprop ro.product.device)" = chopin
javac --release 8 -Xlint:-options -cp "$android_jar" -d "$work" "$source_dir/CodecCheck.java"
"$sdk/build-tools/$tools/d8" --lib "$android_jar" --output "$work" "$work/CodecCheck.class"
jar cf "$work/codec.jar" -C "$work" classes.dex
remote=$(adb -s "$serial" shell 'mktemp -d /data/local/tmp/chopin-avc.XXXXXXXX')
[[ "$remote" =~ ^/data/local/tmp/chopin-avc\.[a-zA-Z0-9]{8}$ ]]
adb -s "$serial" push "$work/codec.jar" "$remote/codec.jar"
timeout 55 adb -s "$serial" shell "chmod 444 $remote/codec.jar && CLASSPATH=$remote/codec.jar app_process /system/bin CodecCheck" |tee "$work/report"
grep -qx 'PASS MTK AVC roundtrip' "$work/report"
