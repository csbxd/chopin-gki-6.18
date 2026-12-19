#!/usr/bin/env bash
# Reuse the private lab15 ramdisk and the verified K10A display profile.
# Work from the directory containing local/{phone,host,corner-src}.
set -euo pipefail
umask 077
if [[ $# -ne 3 ]]; then
    echo 'Usage: pack-host.sh KLEAF_DIST SESSION_RAMDISK NEW_OUTPUT_DIRECTORY' >&2
    exit 2
fi
tools=$(cd "$(dirname "$0")" && pwd)
dist=$(realpath -e "$1")
ramdisk=$(realpath -e "$2")
target=$(realpath -m "$3")
[[ ! -e "$target" && ! -L "$3" && -f "$dist/Image.gz" ]]
(
    cd "$dist"
    # Private local archives can omit vmlinux.
    for path in Image.gz kernel_aarch64_dot_config kernel_aarch64_Module.symvers; do
        grep -E "^[[:xdigit:]]{64}  $path$" core.sha256 | sha256sum --quiet -c -
    done
)
args=()
if grep -qx CONFIG_MTK_COMBO_WIFI=y "$dist/kernel_aarch64_dot_config"; then
    args+=(--wlan)
fi
mkdir "$target"
if [[ -e "$dist/chopin-session.ko" ]]; then
    modules=()
    if [[ -e "$dist/chopin-keypad.ko" ]]; then args+=(--rom); fi
    if grep -qx CONFIG_MTK_BTIF=m "$dist/kernel_aarch64_dot_config"; then args+=(--btif); fi
    if [[ ${LOAD_GPU:-0} == 1 ]]; then modules+=(--gpu); fi
    if [[ -e "$dist/mt6893-mt6359.ko" ]]; then args+=(--audio); fi
    if [[ -e "$dist/snd-soc-mt6359.ko" ]]; then args+=(--mic); fi
    if [[ ${LOAD_AUDIO:-0} == 1 ]]; then modules+=(--audio); fi
    if [[ -e "$dist/chopin-st21nfc.ko" ]]; then args+=(--st21); fi
    if [[ -e "$dist/chopin-scp.ko" ]]; then args+=(--scp); fi
    if [[ ${LOAD_SENSORS:-0} == 1 ]]; then args+=(--hf); fi
    if [[ -e "$dist/chopin-pmu.ko" ]]; then args+=(--pmu); fi
    if [[ -e "$dist/chopin-goodix.ko" ]]; then args+=(--goodix); fi
    if [[ -e "$dist/chopin-camera.ko" ]]; then args+=(--camera-id); fi
    if [[ -e "$dist/mtk_iommu.ko" ]]; then args+=(--camera-memory); fi
    if [[ -n "${CHOPIN_CCU_FW:-}" ]]; then modules+=(--ccu "$CHOPIN_CCU_FW"); fi
    if [[ -e "$dist/chopin-cpu.ko" ]]; then args+=(--cpu-observe); fi
    if [[ ${CHOPIN_NATIVE_DRM:-0} == 1 && -e "$dist/chopin_drm.ko" ]]; then
        args+=(--native-drm)
    elif [[ -e "$dist/chopin-present.ko" ]]; then
        args+=(--present --display-hz "${CHOPIN_DISPLAY_HZ:-120}")
    fi
    if [[ ${LOAD_TORCH:-0} == 1 ]]; then args+=(--torch); fi
    if [[ ${CHOPIN_UNSAFE_NO_THERMAL_LIMIT:-0} == 1 ]]; then args+=(--unsafe-no-thermal-limit); fi
    if [[ -e "$dist/chopin-aw8697.ko" ]]; then
        args+=(--haptic)
        modules+=(--waves "${CHOPIN_AW_FW:?provide the matching private aw8697_haptic.bin}")
    fi
    python3 "$tools/first_stage_modules.py" "$dist" "$ramdisk" "$target/ramdisk.gz" "${modules[@]}" >"$target/modules.json"
    ramdisk=$target/ramdisk.gz
    args+=(--first-stage-modules)
fi
if [[ ${CHOPIN_NATIVE_DRM:-0} == 1 ]]; then
    exec python3 "$tools/pack-probe.py" "$dist/Image.gz" --ramdisk "$ramdisk" \
        --dir "$target" --slot a --mode nvhe --io --mitee --rpmb-readonly \
        --trial-watchdog --vm-session --lvts --power-key --gauge \
        --usb-detect --touch --rtc --idle-wfi --light-check \
        --light-control "${args[@]}"
fi
exec python3 "$tools/pack-probe.py" "$dist/Image.gz" --ramdisk "$ramdisk" \
    --dir "$target" --slot a --mode nvhe --io --mitee --rpmb-readonly \
    --trial-watchdog --vm-session --bootfb --lvts --power-key --gauge \
    --usb-detect --touch --rtc --idle-wfi --scanout-check --light-check \
    --light-control --display-bus observe --links --corner-patterns local/corner-src \
    "${args[@]}"
