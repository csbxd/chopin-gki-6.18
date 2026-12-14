#!/bin/bash
# Build Android software EGL/GLES against an existing arm64 AOSP output.
set -euo pipefail
: "${ROM:?Android source}" "${NDK:?Android NDK}"
bin=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
dest=$(realpath -m "${1:?output directory}")
mkdir -p "$dest/pc"
cat >"$dest/pc/libdrm.pc" <<PC
Name: libdrm
Description: matching vendor libdrm
Version: $(sed -n "s/^  version : '\([^']*\)'.*/\1/p" "$ROM/external/libdrm/meson.build" |head -1)
Cflags: -I$ROM/external/libdrm -I$ROM/external/libdrm/include/drm
Libs: -L$ROM/out/target/product/chopin/vendor/lib64 -ldrm
PC
cat >"$dest/cross.ini" <<CROSS
[binaries]
c = '$bin/aarch64-linux-android35-clang'
cpp = '$bin/aarch64-linux-android35-clang++'
ar = '$bin/llvm-ar'
strip = '$bin/llvm-strip'
pkg-config = '/usr/bin/pkg-config'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
[properties]
needs_exe_wrapper = true
pkg_config_libdir = '$dest/pc'
[built-in options]
cpp_link_args = ['-static-libstdc++']
CROSS
# Pin Mesa generators to the host Python environment that supplies Mako.
python3 -c 'import mako,packaging'
mesa=875160ed32cc5bc32777fa04870a0a57ed38c987
patchfile=$(realpath "$(dirname "$0")/../patches/mesa-softpipe.patch")
mkdir -p "$dest/source"
git -C "$ROM/external/mesa3d" archive "$mesa" | tar -xm -C "$dest/source"
patch --no-backup-if-mismatch -d "$dest/source" -p1 <"$patchfile"
grep -q "^python_exec_list = \['python3'\]" "$dest/source/meson.build" || sed -i -e "/^python_exec_list = /,/^ .*'python'\]/c\python_exec_list = ['python3']" "$dest/source/meson.build"
cat >"$dest/pc/zlib.pc" <<PC
Name: zlib
Description: Android NDK zlib
Version: $(awk '/^#define ZLIB_VERSION /{gsub(/"/,"",$3); print $3;exit}' "$bin/../sysroot/usr/include/zlib.h")
Libs: -lz
PC
# Only the simple framebuffer is present, so this driver must not require a DRM render node.
drivers=softpipe
if [[ ${PAN_G77:-0} == 1 ]]; then
    drivers=panfrost,softpipe
    patch --no-backup-if-mismatch -d "$dest/source" -p1 <"$(dirname "$patchfile")/mesa-g77.patch"
    patch --no-backup-if-mismatch -d "$dest/source" -p1 <"$(dirname "$patchfile")/mesa-dmabuf.patch"
    python3 "$(dirname "$0")/mesa-g77-reuse.py" "$dest/source" "${LIBPAN_GEN:?native libpan outputs required}"
else
    sed -i 's/"MESA_ANDROID_NO_KMS_SWRAST", false/"MESA_ANDROID_NO_KMS_SWRAST", true/' "$dest/source/src/egl/drivers/dri2/platform_android.c"
fi
meson setup --reconfigure "$dest/build" "$dest/source" --cross-file="$dest/cross.ini" \
  --prefix=/vendor --libdir=lib64 --buildtype=release --wrap-mode=nofallback \
  -Dplatforms=android -Dandroid-stub=true -Dplatform-sdk-version=35 \
  -Dgallium-drivers="$drivers" -Dllvm=disabled -Dvulkan-drivers= -Dglx=disabled \
  -Dgbm=disabled -Dopengl=false -Dgles1=enabled -Dgles2=enabled -Degl=enabled \
  -Dandroid-libbacktrace=disabled -Dandroid-libperfetto=disabled \
  -Dzstd=disabled -Dzlib=enabled -Dbuild-tests=false -Degl-lib-suffix=_mesa -Dgles-lib-suffix=_mesa \
  -Dshared-glapi=enabled -Dglvnd=disabled -Db_lto=false
ninja -j16 -C "$dest/build"
mkdir -p "$dest/egl"
for f in "$dest/build/src"/{egl/libEGL_mesa.so,mesa/glapi/es1api/libGLESv1_CM_mesa.so,mesa/glapi/es2api/libGLESv2_mesa.so,gallium/targets/dri/libgallium_dri.so}; do
    out="$dest/egl/${f##*/}"
    "$bin/llvm-strip" --strip-unneeded -o "$out" "$f"
    patchelf --set-rpath '$ORIGIN' "$out"
    readelf -d "$out" | grep -E "SONAME|RUNPATH"
done
if [[ ${PAN_G77:-0} == 1 ]]; then
    # Only the bundled EGL and Gallium libraries need the board-aware platform
    # discovery. All other Android clients keep their original libdrm.
    mkdir -p "$dest/libdrm"
    git -C "$ROM/external/libdrm" archive 12b44e2c3b5186a7e84a5f21830b077cb8587861 |
        tar -xm -C "$dest/libdrm"
    cp "$dest/source/include/drm-uapi/panfrost_drm.h" "$dest/libdrm/include/drm/"
    patch --no-backup-if-mismatch -d "$dest/libdrm" -p1 <"$(dirname "$patchfile")/chopin-libdrm.patch"
    meson setup "$dest/drm-build" "$dest/libdrm" --cross-file="$dest/cross.ini" \
        --auto-features=disabled -Dtests=false -Dlibkms=false -Dinstall-test-programs=false \
        --buildtype=release --wrap-mode=nofallback
    ninja -j16 -C "$dest/drm-build"
    "$bin/llvm-strip" --strip-unneeded -o "$dest/egl/libdrm_chopin.so" "$dest/drm-build/libdrm.so"
    patchelf --set-soname libdrm_chopin.so "$dest/egl/libdrm_chopin.so"
    for lib in libEGL_mesa.so libgallium_dri.so; do
        patchelf --replace-needed libdrm.so libdrm_chopin.so "$dest/egl/$lib"
    done
fi
