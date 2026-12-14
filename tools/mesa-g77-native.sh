#!/usr/bin/env bash
# Precompute libpan with the native CL compiler. The Android target cannot run it.
set -euo pipefail
tools=$(cd "$(dirname "$0")" && pwd)
src=$(realpath -e "$1")
dest=$(realpath -m "$2")
mkdir -p "$dest"
cd "$dest"
mkdir source
git -C "$src" archive 875160ed32cc5bc32777fa04870a0a57ed38c987 | tar x -C source
patch --no-backup-if-mismatch -p1 -d source < "$tools/../patches/mesa-g77.patch"
grep -q "^python_exec_list = \['python3'\]" source/meson.build || sed -i -e "/^python_exec_list = /,/^ .*'python'\]/c\\python_exec_list = ['python3']" source/meson.build
meson setup build source --buildtype=release --wrap-mode=nofallback -Dplatforms= \
   -Dgallium-drivers=panfrost -Dllvm=disabled -Dvulkan-drivers= -Dglx=disabled \
   -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled \
   -Dbuild-tests=false -Dmesa-clc=system -Db_lto=false
args=()
for n in 4 5 6 7 9 10 12 13; do
    args+=(src/panfrost/libpan/libpan_v$n.cpp src/panfrost/libpan/libpan_shaders_v$n.c)
done
ninja -j7 -C build "${args[@]}"
cd build/src/panfrost/libpan
sha256sum libpan*.{cpp,c,h} >SHA256SUMS
