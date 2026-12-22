    // Only the signed test boot image provides this EROFS. The OTA partitions
    // and the normal boot path are unchanged. Never attach a writable loop.
    const char* ctl_path = "/dev/chopin-loop-ctl";
    const char* loop_path = "/dev/chopin-loop";
    const char* graphic_path = "/mnt/chopin-gfx";
    CHECK(mknod(ctl_path, S_IFCHR | 0600, makedev(10, 237)) == 0);
    int ctl = open(ctl_path, O_RDWR | O_CLOEXEC);
    CHECK(ctl >= 0);
    int index = ioctl(ctl, LOOP_CTL_GET_FREE);
    CHECK(index >= 0);
    close(ctl);
    unlink(ctl_path);
    std::string loop_device;
    CHECK(android::base::ReadFileToString("/sys/class/block/loop" +
         std::to_string(index)+"/dev", &loop_device));
    unsigned loop_major, loop_minor;
    CHECK(sscanf(loop_device.c_str(), "%u:%u", &loop_major, &loop_minor) == 2);
    CHECK(loop_major == 7);
    CHECK(mknod(loop_path, S_IFBLK | 0600, makedev(loop_major,loop_minor)) == 0);
    int loop = open(loop_path, O_RDONLY | O_CLOEXEC);
    CHECK(loop >= 0);
    struct loop_config config = {};
    config.fd = graphics_fd;
    config.info.lo_flags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR;
    CHECK(ioctl(loop, LOOP_CONFIGURE, &config) == 0);
    CHECK(mkdir(graphic_path, 0700) == 0);
    const unsigned long flags = MS_RDONLY | MS_NODEV;
    if (mount(loop_path, graphic_path, "erofs", flags, nullptr) != 0) {
        PLOG(FATAL) << "chopin graphics EROFS mount";
    }
    close(loop);
    close(graphics_fd);
    unlink(loop_path);
    const bool native_drm = (access("/sys/module/chopin_drm", F_OK) == 0 ||
                             access("/dev/dri/card0", F_OK) == 0);
    if (!native_drm) {
        // File-specific binds preserve normal vendor labels, in particular for
        // the unrelated early Keymaster and Gatekeeper services.
        for (const char* sub : {"/build.prop", "/etc/vintf/manifest.xml",
                                 "/etc/init/android.hardware.graphics.allocator@4.0-service-mediatek.rc",
                                 "/bin/hw/android.hardware.graphics.composer@2.3-service",
                                 "/bin/hw/android.hardware.graphics.allocator@4.0-service-mediatek",
                                 "/lib64/hw", "/lib64/libui.so"}) {
            auto dest = std::string("/vendor") + sub;
            auto src = std::string(graphic_path) + dest;
            CHECK(mount(src.c_str(), dest.c_str(), nullptr, MS_BIND, nullptr) == 0);
        }
        const auto mesa_egl = std::string(graphic_path) + "/vendor/lib64/egl/libEGL_mesa.so";
        if (access(mesa_egl.c_str(), F_OK) == 0) {
            CHECK(mount((std::string(graphic_path) + "/vendor/lib64/egl").c_str(),
                        "/vendor/lib64/egl", nullptr, MS_BIND, nullptr) == 0);
        }
    } else {
        LOG(INFO) << "chopin: native MTK DRM active, keeping stock vendor HWC/Gralloc4/Mali/EGL/Vulkan/build.prop";
    }
    const auto powerhint = std::string(graphic_path) + "/vendor/etc/powerhint.json";
    if (access(powerhint.c_str(), F_OK) == 0) {
        CHECK(mount(powerhint.c_str(), "/vendor/etc/powerhint.json",
                    nullptr, MS_BIND, nullptr) == 0);
        LOG(INFO) << "chopin: uclamp powerhint.json mounted";
    }
    const auto thermal = std::string(graphic_path) + "/vendor/etc/thermal_info_config.json";
    if (access(thermal.c_str(), F_OK) == 0) {
        CHECK(mount(thermal.c_str(), "/vendor/etc/thermal_info_config.json",
                    nullptr, MS_BIND, nullptr) == 0);
        LOG(INFO) << "chopin: LVTS trial config mounted";
    }
    const char* charge_rc = "/vendor/etc/init/vendor.lineage.health-service.default.rc";
    const char* charge_xml = "/vendor/etc/vintf/manifest/vendor.lineage.health-service.default.xml";
    if (access((std::string(graphic_path) + charge_rc).c_str(), F_OK) == 0) {
        for (const char* target : {charge_rc, charge_xml}) {
            auto src = std::string(graphic_path) + target;
            // Decide once for the rc/xml pair, even if the PMU probes mid-loop.
            if (target == charge_rc) {
                bool mask = access("/sys/module/chopin_battery", F_OK) != 0 &&
                            access("/sys/class/power_supply/battery/input_suspend", F_OK) != 0;
                if (!mask) break;
            }
            CHECK(mount(src.c_str(), target, nullptr, MS_BIND, nullptr) == 0);
            LOG(INFO) << "chopin: masking Lineage Health extension " << target;
        }
    }
    // Enable the primary playback backend only when the expected AFE has
    // registered its PCM. No changes to the control system or vendor partition.
    const char* speaker_hal = "/vendor/lib/hw/audio.primary.mt6893.so";
    const char* speaker_policy = "/vendor/etc/audio_policy_configuration.xml";
    std::string card_id;
    if (!access((std::string(graphic_path)+speaker_hal).c_str(), F_OK) &&
        !access("/sys/class/sound/pcmC0D0p", F_OK) &&
        android::base::ReadFileToString("/proc/asound/card0/id", &card_id) &&
        card_id == "mt6893mt6359\n") {
        const char* mic_policy = "/vendor/etc/audio_policy_chopin_capture.xml";
        bool mic = !access("/sys/class/sound/pcmC0D1c", F_OK) &&
                   !access((std::string(graphic_path)+mic_policy).c_str(), F_OK);
        for (const char* path : {speaker_hal,speaker_policy}) {
            auto source = std::string(graphic_path)+
                          ((mic && !strcmp(path,speaker_policy)) ? mic_policy : path);
            CHECK(mount(source.c_str(), path, nullptr, MS_BIND, nullptr) == 0);
        }
        LOG(INFO) << "chopin: I2S3 media playback ready, UL1 capture=" << mic;
    }
    // Driver registration can precede deferred IOMMU/GCE probes. Camera
    // endpoints use misc minors and do not appear by name in /proc/devices.
    const bool native_vcodec = access("/sys/module/chopin_vcodec", F_OK) == 0;
    const bool native_camera = access("/sys/module/chopin_camera", F_OK) == 0;
    std::string device_list;
    const bool have_devices = android::base::ReadFileToString("/proc/devices", &device_list);
    for (const char* path : {"/system/etc/init/bootanim.rc",
                             "/vendor/etc/ueventd.rc",
                             "/vendor/etc/init/hw/init.mt6893.usb.rc",
                             "/vendor/etc/init/vpud.rc",
                             "/vendor/etc/init/miteelog.rc",
                             "/vendor/etc/init/camerahalserver.rc",
                             "/vendor/etc/init/vendor.mediatek.hardware.pq@2.2-service.rc"}) {
        if (native_drm && (!strcmp(path, "/system/etc/init/bootanim.rc") ||
                           !strcmp(path, "/vendor/etc/ueventd.rc") ||
                           !strcmp(path, "/vendor/etc/init/vendor.mediatek.hardware.pq@2.2-service.rc")))
            continue;
        if (!strcmp(path, "/vendor/etc/init/vpud.rc") &&
            (native_vcodec || !have_devices || device_list.find(" vpu\n") != std::string::npos ||
             device_list.find(" vcu\n") != std::string::npos))
            continue;
        if (!strcmp(path, "/vendor/etc/init/camerahalserver.rc") &&
            (native_camera || !have_devices || device_list.find("seninf") != std::string::npos ||
             device_list.find("kd_camera_hw") != std::string::npos))
            continue;
        if (!strcmp(path, "/vendor/etc/init/miteelog.rc") && access("/proc/mitee_log", F_OK) == 0)
            continue;
        auto src = std::string(graphic_path) + path;
        if (access(src.c_str(), F_OK) == 0)
            CHECK(mount(src.c_str(), path, nullptr, MS_BIND, nullptr) == 0);
    }
    if (!native_drm) {
        const char* ui = "/system/lib64/libui.so";
        CHECK(mount((std::string(graphic_path) + ui).c_str(), ui, nullptr, MS_BIND, nullptr) == 0);
        const char* hwui = "/system/lib64/libhwui.so";
        auto renderer = std::string(graphic_path) + hwui;
        if (access(renderer.c_str(), F_OK) == 0) {
            CHECK(mount(renderer.c_str(), hwui, nullptr, MS_BIND, nullptr) == 0);
            LOG(INFO) << "chopin: G77 scratch texture trial";
        }
    }
    LOG(INFO) << "chopin: graphics test mounted";
