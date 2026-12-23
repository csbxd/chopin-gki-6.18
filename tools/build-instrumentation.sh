#!/usr/bin/env bash
set -euo pipefail
umask 077
kind=${1:?select a test application}
shift
case "$kind" in
    mic|motion|audio|ethernet|media|transition|scroll|side|camera) ;;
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
assets=()
if [[ $kind == transition ]]; then
    (cd "$tmp" && python3 "$src/fixtures.py" "$tmp/video")
    assets=(-A "$tmp/video" -0 hvc)
elif [[ $kind == media ]]; then
    mkdir "$tmp/video"
    ffmpeg -v error -nostdin -f lavfi -i 'testsrc2=size=1920x1080:rate=30:duration=2' \
        -f lavfi -i 'sine=frequency=750:sample_rate=48000:duration=2' \
        -c:v libx264 -threads 4 -profile:v main -preset veryfast -crf 22 -g 30 -bf 0 \
        -pix_fmt yuv420p -c:a aac -ac 2 -b:a 112k -movflags +faststart "$tmp/video/avc.mp4"
    ffmpeg -v error -nostdin -f lavfi -i 'testsrc2=size=1280x720:rate=30:duration=2' \
        -c:v libvpx-vp9 -threads 4 -row-mt 1 -deadline realtime -cpu-used 7 -b:v 2M \
        -g 30 -pix_fmt yuv420p "$tmp/video/vp9.webm"
    # Some host FFmpeg packages ship an HEVC decoder but no libx265.
    pattern='testsrc2=size=1280x720:rate=30:duration=2'
    if ffmpeg -hide_banner -encoders 2>/dev/null | grep -w libx265 >/dev/null; then
        ffmpeg -v error -nostdin -f lavfi -i "$pattern" -c:v libx265 -preset veryfast \
            -x265-params 'pools=4:log-level=error' -pix_fmt yuv420p -tag:v hvc1 \
            -movflags +faststart "$tmp/video/hevc.mp4"
    elif command -v x265 >/dev/null; then
        ffmpeg -v error -nostdin -f lavfi -i "$pattern" -pix_fmt yuv420p -f yuv4mpegpipe - | \
            x265 --y4m --input - --pools 4 --log-level error --preset veryfast --bframes 0 -o "$tmp/sample.hevc"
        ffmpeg -v error -nostdin -r 30 -i "$tmp/sample.hevc" -c:v copy -tag:v hvc1 \
            -movflags +faststart "$tmp/video/hevc.mp4"
    else
        echo 'HEVC fixture skipped (no x265 encoder)' >&2
    fi
    ffmpeg -v error -nostdin -f lavfi -i 'testsrc2=size=1920x1080:rate=60:duration=12' \
        -c:v libx264 -threads 6 -preset veryfast -b:v 5M -g 60 \
        -pix_fmt yuv420p -movflags +faststart "$tmp/video/hd60.mp4"
    assets=(-A "$tmp/video" -0 mp4 -0 webm)
fi
javac --release 11 -classpath "$api" -d "$tmp/classes" "$src/"*.java
"$bt/d8" --lib "$api" --min-api 30 --output "$tmp/dex" "$tmp"/classes/org/chopinlab/*/*.class
"$bt/aapt2" link -I "$api" --manifest "$src/AndroidManifest.xml" "${assets[@]}" -o "$tmp/app.apk"
(cd "$tmp/dex" && zip -q ../app.apk classes.dex)
"$bt/zipalign" -f 4 "$tmp/app.apk" "$tmp/aligned.apk"
keytool -genkeypair -keystore "$tmp/test.p12" -storepass labtest -alias lab -keyalg RSA -keysize 2048 -dname "CN=Temporary $kind probe" -validity 2
"$bt/apksigner" sign --ks "$tmp/test.p12" --ks-pass pass:labtest --out "$out" "$tmp/aligned.apk"
"$bt/apksigner" verify "$out"
