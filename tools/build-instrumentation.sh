#!/usr/bin/env bash
set -euo pipefail
umask 077
kind=${1:?select a test application}
shift
case "$kind" in
    mic|motion|audio|ethernet) ;;
    *) echo "unknown test application" >&2; exit 2 ;;
esac
src=$(cd "$(dirname "$0")/../test/$kind" && pwd)
sdk=${ANDROID_HOME:-$HOME/Android/Sdk}
bt=$sdk/build-tools/${BUILD_TOOLS:-36.0.0}
api=$sdk/platforms/android-36/android.jar
out=${1:?output path for test APK}
[[ ! -e $out && ! -L $out && ! -e $out.idsig && ! -L $out.idsig ]]
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/classes" "$tmp/dex"
javac --release 11 -classpath "$api" -d "$tmp/classes" "$src/"*.java
"$bt/d8" --lib "$api" --min-api 30 --output "$tmp/dex" "$tmp"/classes/org/chopinlab/*/*.class
"$bt/aapt2" link -I "$api" --manifest "$src/AndroidManifest.xml" -o "$tmp/app.apk"
(cd "$tmp/dex" && zip -q ../app.apk classes.dex)
"$bt/zipalign" -f 4 "$tmp/app.apk" "$tmp/aligned.apk"
keytool -genkeypair -keystore "$tmp/test.p12" -storepass labtest -alias lab -keyalg RSA -keysize 2048 -dname "CN=Temporary $kind probe" -validity 2
"$bt/apksigner" sign --ks "$tmp/test.p12" --ks-pass pass:labtest --out "$out" "$tmp/aligned.apk"
"$bt/apksigner" verify "$out"
