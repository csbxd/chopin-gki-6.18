#!/system/bin/sh
# Apply only to the exact 64-bit PixelOS build tested on the guest slot.
set -eu
PATH=/system/bin
export PATH
umask 077
cd "${0%/*}" || exit 1
[ ! -e disable ] && [ ! -e remove ] || exit 0
[ "$(getprop ro.product.device)" = chopin ] || exit 0
[ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 0
[ "$(getprop ro.build.version.sdk)" = 37 ] || exit 0
[ "$(getprop ro.zygote)" = zygote64 ] || exit 0

lib=libsfplugin_ccodec.so
target=/system/lib64/$lib
orig=3c80b9f3bbf20de73b7c18d546d08bbc38750ca6d54462cf09e1888000f9bb80
[ "$(sha256sum "$target" | cut -d' ' -f1)" = "$orig" ] || exit 0
[ -f "$lib" ] && [ ! -L "$lib" ] || exit 1
sha256sum -c release.sha256 >/dev/null
# If boot never completed after a mount, keep the original on the next boot.
[ ! -e pending ] || exit 0
chown 0:0 "$lib"
chmod 0644 "$lib"
chcon u:object_r:system_lib_file:s0 "$lib"
touch pending
mount -o bind "$PWD/$lib" "$target"

# Optional vendor half. Keep the framework fix on its own if the ROM
# changes. Only ever patch a private copy of the verified vendor file.
decoder=libcodec2_mtk_vdec.so
source=/vendor/lib64/$decoder
base=985a2986c30024aedec39f7674f71dbfd6022040e3cb9fb95b599bdf4b4290af
fixed=ce6c31c9f960bbb4df375485c5fedb7418f32fa75b3d5d5d65364fa041786ed7
hash_file() { sha256sum "$1" | cut -d' ' -f1; }
[ -f "$source" ] && [ "$(hash_file "$source")" = "$base" ] || exit 0
[ ! -L "$decoder" ] || exit 1
if [ ! -f "$decoder" ] || [ "$(hash_file "$decoder")" != "$fixed" ]; then
    tmp=$(mktemp "$PWD/.vdec.XXXXXX")
    trap 'rm -f "$tmp"' EXIT
    cat "$source" >"$tmp"
    for part in pool/*; do
        offset=${part##*/}
        case "$offset" in ''|*[!0-9]*) exit 1 ;; esac
        dd if="$part" of="$tmp" bs=1 seek="$offset" conv=notrunc 2>/dev/null
    done
    [ "$(hash_file "$tmp")" = "$fixed" ] || exit 1
    mv "$tmp" "$decoder"
    trap - EXIT
fi
chown 0:0 "$decoder"
chmod 0644 "$decoder"
chcon u:object_r:vendor_file:s0 "$decoder"
mount -o bind "$PWD/$decoder" "$source"
