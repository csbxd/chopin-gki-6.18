// SPDX-License-Identifier: GPL-2.0-only
// One source for the DDK request constants and the host ramdisk policy.
firmware_registry! {
    HAPTIC, "chopin_aw8697", EarlyRamdisk, c"aw8697_haptic.bin";
    TOUCH, "chopin_touch", EarlyRamdisk, c"novatek_nt36672c_k10a_fw02.bin";
    CCU, "chopin_cam_ccu", VendorRoot, c"lib3a.ccu";
    CCU_LEGACY, "chopin_cam_ccu", VendorRoot, c"chopin-lib3a.ccu";
}
