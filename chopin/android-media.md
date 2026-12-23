# Android 17 的传感器、灯光和本地视频

这些测试用的是同一台 8 GiB 国行 chopin。主内核来自 Google 的 [android17-6.18-lts 固定提交](https://android.googlesource.com/kernel/common/+/3a182c7628ca5d85d08438b5772e0033a5a6b35a/)。设备侧的接口随本机 DT 和签名模块打包，B 槽的原系统继续使用自己的厂商驱动。

## 传感器

通过 [SCP 交接](nanohub.md)启动本机固件。首个 Android 客户端打开 HF manager 时，驱动读取设备标识并注册对应流。硬件通过双路信箱通知主处理器，原始记录留在 44 字节定长的固件队列中。队列头指针和通知包的偏移独立校验。64 位的时钟戳和计数器从通知的第 16、24 字节读取，按 13 MHz 计数换算到 BOOTTIME。

| 实测阶段 | 结果和限制 |
|---|---|
| [注册](../results/128-hf.json) | Android 枚举到传感器，但应用未收到正常流。随后修正了队列指针读取和消息对齐。 |
| [物理传感器](../results/129-sensors.json) | 普通测试应用收到加速度、磁场和陀螺仪连续数据。磁场模长约 317 µT，不能据此判断指南针已校准。前后光感各收到一次零值。 |
| [按变化上报](../results/130-physical.json) | 设备方向已能注册并收到 flush 回调，手机静置期间没有方向变化事件。还需实物旋转和改变光照。 |
| [六路并发](../results/131-fusion.json) | 方向、重力、线性加速度、旋转矢量、游戏旋转矢量和地磁旋转矢量在约 4 秒内各收到 206 至 211 条，均收到 flush 回调。 |
| [持续运行](../results/131-extended.json) | 31,480 条记录经过环形缓冲区，未见越界、丢弃或时间戳异常。76 条控制命令中仍有 11 条报错，重试未恢复这些命令。 |

息屏的 50 Hz 加速度流允许最多 320 毫秒批处理后，20.11 秒收到 1,008 个样本、63 次中断。对照组 10.93 秒收到 550 个样本、550 次中断。这里只统计传感器中断，未测整机续航。

## 手电筒和充电

由 [MT6360 模块](chopin-pmu.c)核对芯片型号并读取故障、充电与电量信息。低电流照明使用独立的时间、温度和故障保护。一次 25 mA、1 秒脉冲中，FLED 使能寄存器经历 00、0a、00，未见故障位。[测量记录](../results/130-physical.json)未确认实际照度变化。充电部分只做[状态观测](../results/128-pmu.json)，未调整电流或电压。

## 默认媒体解码

[第 131 轮](../results/131-media.json)的三个默认软件解码器都在准备输入时失败。MTK Codec2 请求的 mtk_mm 和 mtk_mm-uncached 名称对应系统普通 DMA-BUF 堆。给这两个名字做兼容后，AAC 解出 385,024 字节 PCM，两个视频解码器仍因无法获得 Mapper 4 而退出。

[Gralloc 4](graphics/) 使用原生 HIDL 接口和单个 DMA-BUF 文件描述符。导入时从尺寸和格式重新计算平面布局，校验文件大小及编号。像素、可变元数据和保留区分别对齐。保留 ROM 原版的系统、厂商及媒体 APEX 图形库。Mesa 可经兼容接口读取 YV12 的三个平面偏移。保护内容不分配到普通内存。

[第 132 轮](../results/132-media.json)普通应用播放本地生成的两秒动态色彩图案。1080p H.264 与 720p VP9 各解出 60 帧，各有 60 次呈现回调，前后取样图案发生变化，四个关键系统进程均未重启。两种视频使用 Android 软件解码，源文件为每秒 30 帧。没有进行硬件视频加速、受保护播放或面板刷新率认证。

## 构建与复现

1. 在 layout、ROM、direct 和 G77 配置上启用 CHOPIN_CCF、CHOPIN_SCP、CHOPIN_HF、CHOPIN_PMU，打包时启用 LOAD_SENSORS 和 LOAD_TORCH。需搭配本机的音频、触控、I²C 和安全监测配置。
2. 在配套 Android 源码根目录运行 tools/graphics4.py，传入本地 Soong 命令目录及独立输出目录 graphics4。原生 graphics-check 单进程创建两个 mapper 实例，独立读写五种格式，结束时检查没有增加打开的文件描述符。编译 tools/linear-fb.py 时增加 --dma-heap --cached --mapper4，打包 tools/software-vendor.py 时增加 --mapper4。
3. 用 tools/build-instrumentation.sh 的 motion 或 media 目标生成临时测试 APK。media 目标需要 FFmpeg，使用本地生成的图案和正弦波。测试不需要联网，不播放声音。结果由 tools/sensor-proof.py 和 tools/media-proof.py 提取。原始日志、APK、固件和设备数据仅保存在本地。

## MT6893 原厂视频路径回归

B 站视频解码崩溃、缓冲区堆积和慢速取帧测试见 [Android 17 视频解码修复](ccodec/README.md)。

在配套的 Android 17 ROM 中，普通视频由 MediaCodec 硬解。SurfaceFlinger、硬件合成服务和联发科 MMS 还会通过 DpDriver 请求 MDP 转换。只做离屏解码，不能验证屏幕合成。

- 显示侧访问同时检查系统 UID 和三个原厂 SELinux 域。MDP 句柄绑定打开者的域。显示侧 ION 映射只接受本机 RDMA/WROT 对应的 64–67 端口。安全作业和用户直接提交的非零 DMA 地址仍被拒绝。
- UFO 压缩帧使用两个长度表。RDMA 的读取起点、表地址和结束边界具有不同的语义。色度和亮度共用 DMA-BUF 且两张表都属于该缓冲区时，色度结束上界最多到实际分配末尾。长度表的地址检查覆盖首个长度字，不替代对压缩数据内容的验证。
- 非安全视频作业使用 GCE-M 的普通线程 12。内核把已经验证、解析了 FD 的操作编成命令包，按序排队。调用者得到任务编号后可以继续提交，WAIT 和最后一次关闭负责等待完成、释放映射。设备进入休眠前先关闭提交入口并排空工作队列。相机专用的传感器作业沿用原有路径。
- 4.14 可按引擎冲突情况调度多个普通线程。本实现只使用一个硬件线程，保留对相机及编解码器电源切换的互斥。GCE-M 与显示和 VCU 的 GCE 分开。安装前检查最终合并设备树中的 mailbox、IRQ 和两路时钟。运行时检查 receiver 的 mdp_gce、mdp_run 计数和对应 IRQ，确认实际走硬件队列。

### 复现方法

使用 tools/build-instrumentation.sh 的 media 目标生成测试 APK。测试不需要网络。HEVC 样片依赖 FFmpeg 的 libx265 编码器或 x265 命令。先在测试设备安装该 APK，选用与原厂相同的亮屏及温控条件。下列参数使 12 秒的本地 1080p60 样片在同一个硬件解码会话中连续播放 8 次。另一次测试可以加入 `-e switchLayout 1`，在播放过程中反复调整方向和窗口尺寸。锁屏上展示测试图案需要显式传入 `-e showOnLock 1`，不会解锁设备。

```sh
adb shell am instrument -w -e track hd60 -e loops 8 org.chopinlab.mediaprobe/.Probe >result &
player=$!
adb shell sh <test/media/latency.sh >present.tsv
wait "$player"
python3 tools/media-present.py present.tsv
```

单独记录整屏横屏 `-e landscape 1`、视频旋转 `-e rotation 90`、缩小画面 `-e scale 45`、HEVC `-e track hevc`。使用 `-e track hd60 -e loops 25` 进行五分钟连续播放。渲染回调数和实际呈现帧间隔分开核对。SurfaceFlinger 的历史窗口必须连续覆盖同一层，若测试中图层重建或样本不连续，需要分别统计。检查硬件合成服务、SurfaceFlinger、system_server 和媒体服务的进程号，排除异常重启。另测一次休眠唤醒后重新播放。
