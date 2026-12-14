# Android 17 桌面硬件渲染

这份记录针对 8 GiB 国行 chopin 和 K10A 屏幕。Android 仍通过 framebuffer 合成器提交画面，GPU 负责应用和系统合成渲染。保留 B 槽的 4.14 系统和上一次可启动的 A 槽本机归档。

## 适配

- 在锁定的 Google 6.18 驱动中加入 G77 的型号、特性和勘误。参考 [MT6891-Mainline 的 G77 实现](https://github.com/MT6891-Mainline/linux/tree/db705ec9e0791ddf3792f6dcd66daa8e9ae55f40/drivers/gpu/drm/panfrost)和[硬件移植记录](https://github.com/MT6891-Mainline/docs/blob/5b0a40282f947cf746c347151e71e5735218310e/chopin/linux/archive/GPU-HANDOFF.md)。保留固件交付的供电与频率，驱动中的 350 MHz 是名义值，没有增加调频接口。保持对现有模块签名、温区和电池监控的要求。
- Android Mesa 使用与 ROM 相同的源码，在 ARM64 环境预生成 libpan，交叉编译 Panfrost 和 softpipe。应用没有通用平台 uevent 读取权限。Mesa 的私有 libdrm 用渲染节点、驱动名和 GPU 产品 ID 确认 G77，系统其余客户端继续使用原版 libdrm。
- Gralloc 分配有缓存的线性 DMA-BUF。在 CPU 映射的读写边界进行 DMA_BUF_IOCTL_SYNC。合成器把 1088 像素行跨度内的 1080 个有效像素交给 2400 行的显示缓冲区，按目标像素格式转换红蓝通道。
- 按设备树验证键盘扫描器的两个键码和去抖参数。系统已识别音量加减，未以人工按键确认实际触发。没有传感器或编解码设备节点时，A 槽暂缓启动对应的厂商服务，避免反复崩溃。相机框架保留，拍照仍不可用。

## 实机过程

| 轮次 | 观察 |
|---|---|
| 107 | 两个音量键已注册。约第 32 秒重启，回到原 B 槽，未取得能够单独证明故障原因的崩溃堆栈。 |
| [108](../results/108-rom.json) | 沿用内核和 ramdisk，仅保留未由消费者接管的电源。两路已开启的供电在 30 秒前均无使用者。越过该时点后系统完成启动。单独加载 GPU 模块并核对 1080 × 2400 RGBA 图像，系统桌面仍为软件渲染。 |
| 109 | 直接切换 Android 图形库后，平台枚举失败，软件回退无法导入 DMA-BUF。SurfaceFlinger 退出，恢复到 B。 |
| [110](../results/110-rom.json) | 改用实际 DRM 查询并支持 DMA-BUF 回退。SurfaceFlinger 报告 Mali-G77 MC9，设置页面正常绘制。 |
| [111](../results/111-rom.json) | 加入 CPU 同步、有缓存分配和已完成帧的提交。原有 KMI 清单仍[全部匹配](../results/111-kmi.json)，[关键结构位置](../results/111-layout.json)保持不变。 |

[设置页滑动采样](../results/111-frames.json)在两次开机后分别从 Android 的 DisplaySettingsActivity 开始，先向上滑动 420 毫秒，再向下滑动 440 毫秒。两次的 gfxinfo 统计均包含页面启动。第 110 轮共 52 帧，36 帧卡顿，耗时中位数 117 毫秒。第 111 轮共 96 帧，41 帧卡顿，中位数 23 毫秒。该样本不能代表其他应用或屏幕实际刷新率。内存拷贝对照见 test/framecopy.c，目标是匿名映射，不写手机屏幕。

## 复现

在 [lab20](gki-layout.md) 的 layout 配置上加 CHOPIN_ROM=1。通过 tools/mesa-g77-native.sh 指定 Android Mesa 源码和独立构建目录。把生成的 build/src/panfrost/libpan 作为 LIBPAN_GEN，设置 PAN_G77=1，使用 tools/softpipe.sh 构建 Android EGL。tools/linear-fb.py 传入 --dma-heap --cached。Android overlay 的同级目录需有 egl、linear、compat 三个输出，给 software-vendor.py 加 --g77 --defer-missing-media。原有 Soong 命令必须来自本次 ROM 的匹配产物。

硬件启用先用仅加载音量键的测试版本进入系统，以 tools/g77-check.py RUN attach 加载配套模块，随后用 render --egl DIR --mode gpu-padded 检查独立图像。确认兼容后才以 LOAD_GPU=1 打包带 G77 图形库的启动镜像。未调整系统级 SELinux 策略，未发布固件和设备私有数据。
