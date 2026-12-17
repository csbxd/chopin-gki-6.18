#!/usr/bin/env bash
# Build the locked Google kernel independently of any phone experiments.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "${1:?usage: build-gki.sh PATH_TO_WORKSPACE [dist-dir]}"
variant=${VARIANT:-base}
opts=()
case "$variant" in
  base) ;;
  device|root|board|trial|chopin)
    target=chopin_gki618
    if [[ -e "$target" && ! -f "$target/.generated-by-chopin" ]]; then
      echo "Refusing to replace $target" >&2
      exit 1
    fi
    mkdir -p "$target"
    touch "$target/.generated-by-chopin"
    cp "$root/chopin/"{BUILD.bazel,chopin_defconfig} "$target/"
    opts+=(--defconfig_fragment=//$target:chopin_defconfig)
    ;;
  *) echo "Unknown VARIANT: $variant" >&2; exit 1;;
esac
dist=$(realpath -m "${2:-$PWD/out/chopin-$variant}")
while read -r mode type sha path; do
  case "$path" in prebuilts/fuchsia_sdk|prebuilts/vmm|test/ltp|u-boot) continue;; esac
  actual=$(git -C "$path" rev-parse HEAD)
  if [ "$actual" != "$sha" ]; then echo "mismatch $path $actual, expected $sha" >&2; exit 1; fi
done < "$root/upstream/superproject.lock"
git -C common diff --exit-code HEAD --quiet
test -x prebuilts/clang/host/linux-x86/clang-r596125/bin/clang
test -x prebuilts/rust-toolchain/linux-x86/1.91.1.p4/bin/rustc
if [[ "$variant" != base ]]; then
  patch="$root/patches/rust-binder-ipc.patch"
  git -C common apply --check "$patch"
  git -C common apply "$patch"
  common_dir=$PWD/common
  trap 'git -C "$common_dir" apply -R "$patch"' EXIT
fi
mkdir -p "$dist"
prefix=()
if [[ "$variant" == board || "$variant" == trial || "$variant" == chopin ]]; then
  cat "$root/chopin/board.config" >> "$target/chopin_defconfig"
fi
if [[ "$variant" == root || "$variant" == board || "$variant" == trial || "$variant" == chopin ]]; then
  if [[ -n ${KSU_SRC:-} ]]; then
    printf '\nCONFIG_KSU=y\n# CONFIG_KSU_DEBUG is not set\n' >> "$target/chopin_defconfig"
    prefix=(python3 "$root/tools/with-kernelsu.py" "$KSU_SRC")
  else
    printf '\nCONFIG_KSU=y\nCONFIG_KSU_TRACEPOINT_HOOK=y\n# CONFIG_KSU_DEBUG is not set\n' >> "$target/chopin_defconfig"
    prefix=(python3 "$root/tools/with-bakasu.py" "${BAKASU_SRC:?Set KSU_SRC or BAKASU_SRC to an external clone path}")
  fi
fi
if [[ -n ${CHOPIN_WLAN_TAR:-} ]]; then
  [[ $variant == chopin && $CHOPIN_WLAN_TAR == /* && -f $CHOPIN_WLAN_TAR ]] ||
    { echo "Use VARIANT=chopin and an absolute CHOPIN_WLAN_TAR path" >&2; exit 1; }
  cat "$root/chopin/wlan.config" >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_GUESTS:-0} != 0 ]]; then
  [[ $variant == chopin ]] || { echo "CHOPIN_GUESTS requires VARIANT=chopin" >&2; exit 1; }
  case "$CHOPIN_GUESTS" in
    1) cat "$root/chopin/guests.config" >> "$target/chopin_defconfig" ;;
    layout)
      sed -i '/^CONFIG_CGROUP_DEVICE=y$/d; /^CONFIG_BRIDGE_NETFILTER=y$/d' "$target/chopin_defconfig"
      sed -i 's/^CONFIG_RFKILL=y$/CONFIG_RFKILL=m/;s/^CONFIG_CFG80211=y$/CONFIG_CFG80211=m/' "$target/chopin_defconfig"
      cat "$root/chopin/guest-layout.config" >> "$target/chopin_defconfig" ;;
    *) echo "Unknown guest profile" >&2; exit 1 ;;
  esac
fi
if [[ ${CHOPIN_ROM:-0} == 1 ]]; then
  [[ ${CHOPIN_GUESTS:-0} == layout && -n ${CHOPIN_WLAN_TAR:-} ]] ||
    { echo "ROM profile needs the modular layout and matched MT6359 patch" >&2; exit 1; }
  cat "$root/chopin/rom.config" >> "$target/chopin_defconfig"
fi
if [[ -n ${CHOPIN_BT_TAR:-} ]]; then
  [[ ${CHOPIN_ROM:-0} == 1 && $CHOPIN_BT_TAR == /* && -f $CHOPIN_BT_TAR ]] ||
    { echo "BTIF requires the ROM profile and absolute archive path" >&2; exit 1; }
  printf '\nCONFIG_MTK_BTIF=m\nCONFIG_UHID=y\n' >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_DIRECT:-0} == 1 ]]; then
  [[ ${CHOPIN_ROM:-0} == 1 ]] || exit 2
  sed -i '/^CONFIG_DRM_SIMPLEDRM=y$/d; /^CONFIG_DRM_FBDEV_EMULATION=y$/d; /^CONFIG_DRM_CLIENT_DEFAULT_FBDEV=y$/d' "$target/chopin_defconfig"
  printf '\n# CONFIG_DRM_SIMPLEDRM is not set\nCONFIG_FB=y\nCONFIG_FB_SIMPLE=y\n' >> "$target/chopin_defconfig"
fi
if [[ -n ${CHOPIN_AUDIO_TAR:-} ]]; then
  [[ -n ${CHOPIN_BT_TAR:-} && $CHOPIN_AUDIO_TAR == /* && -f $CHOPIN_AUDIO_TAR ]] ||
    { echo "Use the modular BT profile and a pinned audio archive" >&2; exit 1; }
  printf '\nCONFIG_SND_SOC_MT8192=m\nCONFIG_SND_SOC_CS35L41_I2C=m\n' >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_ST21:-0} == 1 ]]; then
  [[ -n ${CHOPIN_AUDIO_TAR:-} ]] || { echo "ST21 needs the matched IIC and audio clocks" >&2; exit 1; }
  printf '\nCONFIG_I2C_MT65XX=m\n' >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_HAPTIC:-0} == 1 && ${CHOPIN_ST21:-0} != 1 ]]; then
  echo "IIC9 requires the shared IIC clock provider" >&2
  exit 1
fi
if [[ ${CHOPIN_MIC:-0} == 1 ]]; then
  [[ -n ${CHOPIN_AUDIO_TAR:-} ]] || { echo "Need the matching MT6893 audio profile" >&2; exit 1; }
  printf '\nCONFIG_SND_SOC_MT6359=m\n' >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_SCP:-0} == 1 && ${CHOPIN_ROM:-0} != 1 ]]; then
  echo "K10A SCP requires the modular ROM configuration" >&2
  exit 1
fi
if [[ ${CHOPIN_CCF:-0} == 1 && ${CHOPIN_GUESTS:-0} != layout ]]; then
  echo "CCF module needs the modular layout" >&2
  exit 1
fi
if [[ ${CHOPIN_PMU:-0} == 1 && ${CHOPIN_ST21:-0} != 1 ]]; then
  echo "PMU observer needs the MT8192-class IIC module and clock" >&2
  exit 1
fi
if [[ ${CHOPIN_CAMERA_ID:-0} == 1 && ( ${CHOPIN_HAPTIC:-0} != 1 || ${CHOPIN_ST21:-0} != 1 ) ]]; then
  echo "Camera identification requires the paired IIC7 and IIC9 paths" >&2
  exit 1
fi
if [[ ${CHOPIN_CAM_MM:-0} == 1 ]]; then
  [[ ${CHOPIN_CAMERA_ID:-0} == 1 && ${CHOPIN_GUESTS:-0} == layout ]] || {
    echo "The camera IOMMU profile requires the camera and GKI layout modules" >&2
    exit 1
  }
  printf '\nCONFIG_MTK_IOMMU=m\nCONFIG_MTK_SMI=m\n' >> "$target/chopin_defconfig"
fi
if [[ ${CHOPIN_GOODIX:-0} == 1 && ( ${CHOPIN_PMU:-0} != 1 || ${CHOPIN_AUDIO_TAR:-} == "" ) ]]; then
  echo "Goodix needs the MT6360 and K10A extended clock table" >&2
  exit 1
fi
if [[ ${CHOPIN_CPU_OBSERVE:-0} == 1 && ${CHOPIN_PRESENT:-0} != 1 ]]; then
  echo "CPU observation requires a monitored direct framebuffer" >&2
  exit 1
fi
if [[ ${CHOPIN_PRESENT:-0} == 1 && ( ${CHOPIN_DIRECT:-0} != 1 || ${CHOPIN_GUESTS:-0} != layout ) ]]; then
  echo "K10A present needs the modular direct framebuffer ROM" >&2
  exit 1
fi
if [[ ${CHOPIN_HF:-0} == 1 && ${CHOPIN_SCP:-0} != 1 ]]; then
  echo "The Android sensor interface needs SCP support" >&2
  exit 1
fi
startup=()
if [[ -n ${KLEAF_OUT:-} ]]; then
  [[ $KLEAF_OUT == /* && $KLEAF_OUT != / ]] || { echo "Use an absolute KLEAF_OUT directory" >&2; exit 1; }
  mkdir -p "$KLEAF_OUT"
  startup+=(--output_root="$(realpath "$KLEAF_OUT")")
fi
"${prefix[@]}" tools/bazel "${startup[@]}" run --jobs="${JOBS:-16}" "${opts[@]}" //common:kernel_aarch64_dist -- --destdir="$dist"
cd "$dist"
test -s Image
test -s vmlinux
test -s kernel_aarch64_Module.symvers
sha256sum Image Image.gz kernel_aarch64_dot_config vmlinux kernel_aarch64_Module.symvers > core.sha256
