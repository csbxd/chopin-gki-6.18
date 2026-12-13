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
    const unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV;
    if (mount(loop_path, graphic_path, "erofs", flags, nullptr) != 0) {
        PLOG(FATAL) << "chopin graphics EROFS mount";
    }
    close(loop);
    close(graphics_fd);
    unlink(loop_path);
    for (const char* sub : {"/lib64/hw", "/bin/hw", "/etc/init"}) {
        auto dir = std::string("/vendor") + sub;
        auto lower = std::string("lowerdir=") + graphic_path + sub + ":" + dir;
        if (mount("overlay", dir.c_str(), "overlay", flags, lower.c_str()) != 0) {
            PLOG(FATAL) << "chopin graphics overlay " << dir;
        }
    }
    for (const char* sub : {"/build.prop", "/etc/vintf/manifest.xml"}) {
        auto dest = std::string("/vendor") + sub;
        auto src = std::string(graphic_path) + sub;
        CHECK(mount(src.c_str(), dest.c_str(), nullptr, MS_BIND, nullptr) == 0);
    }
    LOG(INFO) << "chopin: graphics test mounted";
