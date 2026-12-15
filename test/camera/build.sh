#!/usr/bin/env bash
# Build an ephemeral test-only app with a new throwaway signing key.
set -euo pipefail
umask 077
src=$(cd "$(dirname "$0")" && pwd)
out=$1
[[ ! -e "$out" && ! -L "$out" ]]
sdk=${ANDROID_SDK_ROOT:-"$HOME/Android/Sdk"}
tools="$sdk/build-tools/${BUILD_TOOLS_VERSION:-36.1.0}"
jar="$sdk/platforms/android-36/android.jar"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir "$tmp/classes"
javac --release 11 -encoding UTF-8 -classpath "$jar" -d "$tmp/classes" "$src/Check.java"
"$tools/d8" --lib "$jar" --min-api 30 --output "$tmp" "$tmp"/classes/org/chopinlab/camera/*.class
"$tools/aapt2" link -I "$jar" --manifest "$src/AndroidManifest.xml" -o "$tmp/base.apk"
(cd "$tmp" && zip -q -0 base.apk classes.dex)
"$tools/zipalign" -f 4 "$tmp/base.apk" "$tmp/align.apk"
export PROBE_SIGNING_PASSWORD
PROBE_SIGNING_PASSWORD=$(openssl rand -hex 24)
keytool -genkeypair -keystore "$tmp/probe.p12" -storepass:env PROBE_SIGNING_PASSWORD \
    -alias test -dname 'CN=Temporary camera probe' -keyalg RSA -keysize 2048 -validity 2
"$tools/apksigner" sign --ks "$tmp/probe.p12" --ks-pass env:PROBE_SIGNING_PASSWORD \
    --out "$out" "$tmp/align.apk"
"$tools/apksigner" verify "$out"
sha256sum "$out"
