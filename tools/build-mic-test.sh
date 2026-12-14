#!/usr/bin/env bash
set -euo pipefail
umask 077
src=$(cd "$(dirname "$0")/../test/mic" && pwd)
sdk=${ANDROID_HOME:-$HOME/Android/Sdk}
bt=$sdk/build-tools/${BUILD_TOOLS:-36.0.0}
api=$sdk/platforms/android-36/android.jar
out=${1:?output path for test APK}
[[ ! -e $out ]]
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/classes" "$tmp/dex"
javac --release 11 -classpath "$api" -d "$tmp/classes" "$src/Probe.java" "$src/Monitor.java"
"$bt/d8" --lib "$api" --min-api 30 --output "$tmp/dex" "$tmp/classes/org/chopinlab/micprobe/"*.class
"$bt/aapt2" link -I "$api" --manifest "$src/AndroidManifest.xml" -o "$tmp/app.apk"
(cd "$tmp/dex" && zip -q ../app.apk classes.dex)
"$bt/zipalign" -f 4 "$tmp/app.apk" "$tmp/aligned.apk"
keytool -genkeypair -keystore "$tmp/test.p12" -storepass labtest -alias lab -keyalg RSA -keysize 2048 -dname 'CN=Temporary Mic Probe' -validity 2
"$bt/apksigner" sign --ks "$tmp/test.p12" --ks-pass pass:labtest --out "$out" "$tmp/aligned.apk"
"$bt/apksigner" verify "$out"
