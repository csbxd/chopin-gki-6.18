# Chopin GKI 6.18 on PixelOS 17

Apply this patch **after** the pinned PixelOS compatibility series. The tested
device tree is `device/xiaomi/mt6893-common` at tree
`0f3e1991bde374b22f543b34bd37b83374f0fc6c` (local patch commit
`bb9bd2c485a21fb34abd25b5710787f7cd5851a4`).

From the Android source root, point `CHOPIN_GKI` at the kernel project.

```sh
patch="$CHOPIN_GKI/android/mt6893-common/chopin-gki-618.patch"
git -C device/xiaomi/mt6893-common apply --check "$patch"
git -C device/xiaomi/mt6893-common apply "$patch"
export CHOPIN_GKI_618=true
source build/envsetup.sh
lunch custom_chopin_rn10pro-cp2a-user
m vendorimage
```

Only `custom_chopin` and `custom_chopin_rn10pro` opt in. Leave the variable
unset for 4.14. Package the matching GKI boot, vendor and signed AVB images
through the product's normal release process. Virtual A/B slots can share the
same vendor extents, so preserve a verified rollback image.

## What changes

- First API level 30 selects the legacy task profiles after the system defaults.
  Install Android 17's CPU profiles at vendor priority so foreground threads
  join the CPU controller and receive the top-app hints. Remove the optional
  vendor schedtune controller and obsolete sysfs writes.
- Set the default RT utilization minimum to zero. This preserves FIFO/RR
  priorities, explicit task clamps, thermal limits and cgroup requests. It
  avoids asking for full capacity every time an RT housekeeping thread runs.
- Request 80% minimum utilization for the top app during interaction and
  60% during launch (up to 2 seconds). Give the foreground group, including
  compositor threads, 20% during either hint. The interaction handler uses
  a 700 ms minimum and a 200 ms offset, with early release on display idle.
  Both CPU requests return to zero. The governor selects frequencies within
  policy limits. Keep GPU, DRAM and rendering hints independent.
- Use `TARGET_USES_VULKAN` for the default HWUI pipeline. Applications
  selecting GLES explicitly retain their renderer. SurfaceFlinger phase
  offsets and the vendor graphics libraries are unchanged.

## Device checks

With an application in the foreground, check the CPU controller entry for its
main and RenderThread tasks in `/proc/<pid>/task/<tid>/cgroup`. Both should
report `cpu:/top-app`. Sample the clamp during launch, a scroll and idle.

```sh
adb shell cat /proc/sys/kernel/sched_util_clamp_min_rt_default
adb shell cat /dev/cpuctl/top-app/cpu.uclamp.min
adb shell cat /dev/cpuctl/foreground/cpu.uclamp.min
adb shell dumpsys android.hardware.power.IPower/default
adb shell getprop ro.hwui.use_vulkan
adb shell getprop debug.hwui.renderer
adb shell dumpsys gfxinfo com.android.settings | grep Pipeline
```

The debug override should be empty after a test. Check the effective pipeline
in a freshly started process. Preserve user data and compare identical
scrolls on a fixed page, with the same refresh rate and thermal limits.
