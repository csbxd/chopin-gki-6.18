# Chopin 的 Android 17 视频解码修复

Build 250 的 VDEC 参考帧映射修复解决了旧版的 IOMMU 读错误。随后在同一部手机、同一套 Android 17、同一条 B 站视频上，原厂 4.14 B 槽和 6.18 A 槽均出现内存压力和厂商解码服务重启。这里修复两条系统共用的 Android 媒体框架路径。B 槽仍保留原环境。

## 复现和原因

1. 原版在距上一次可用输入超过 500 毫秒后，会给联发科解码器发送没有输出 worklet 的空任务。在一次诊断复现中，触发时尚未到片尾，记录为 `dummy eos=0 elapsed=508`。22 毫秒后应用收到 `DEAD_OBJECT`。两次首发 SIGSEGV 均在 `libcodec2_mtk_vdec.so+0x53d70`，随后才发生 SIGSYS。单独阻止这个任务后，解码器完成 EOS，但客户端仍一度持有至少 768 帧。补丁将这项通知限定回代码注释指定的 Qualcomm 解码器。
2. B 站设置了 Surface，联发科后处理交回的图形块还没有 BufferQueue 分配信息。实测为 `surface=1 bq=0 producer=0 slot=-1`。原先框架认为 Surface 自动限制分配，跳过了对客户端持帧数的检查。补丁在输出锁内核对联发科图形块的实际队列归属。发现未绑定的块后，在本次会话中恢复框架原有的输出槽检查。客户端释放输出后继续供帧，下一次启动重新判断。已入队的输入、显示队列和参考帧仍可暂时持有缓冲区。没有硬编码 21 帧上限，也没有强制回收应用持有的帧。

## 集成与回退

[源码补丁](../../patches/chopin-ccodec.patch) 针对 PixelOS Android 17 的 frameworks/av，基线为 `57b659c1e1af1c025b2e63e2cdd7e18d2037e705`。在干净的对应 ROM 源码根目录执行以下命令。GUESTS 指向此仓库的绝对路径。已经应用过补丁的构建机无需重复应用。

```sh
git -C frameworks/av apply --check "$GUESTS/patches/chopin-ccodec.patch"
git -C frameworks/av apply "$GUESTS/patches/chopin-ccodec.patch"
source build/envsetup.sh
lunch custom_chopin_rn10pro-cp2a-user
m libsfplugin_ccodec
```

整包构建可直接集成修改后的框架。现机采用独立 KernelSU 模块 `chopin_ccodec`，只在设备、API 37、A 槽、64 位 Zygote 和原库哈希均匹配时挂载已验证的库。未改动 boot、system、vendor 分区、SELinux 或 seccomp。禁用模块并重启即可恢复。若挂载后未完成启动，下次开机保留原库。ROM 更新导致原库哈希变化时模块会跳过挂载，需要在对应的 ROM 源码上重新验证。

[打包脚本](../../tools/pack-ccodec.sh) 的两个参数分别为本次验证的库和新 zip 路径。脚本只复封本次通过实机验证的二进制。不同路径或工具链重编的产物即使源码一致也可能有不同的哈希，需单独校验。1.2 版打包还需要 Python 3、llvm-mc 和 llvm-objcopy。仓库不保存厂商二进制。

## 1.2 版的厂商缓冲池同步

原厂 4.14 内核和 Build 250 内核上的 Android 17 都使用同一份 MT6893 硬件解码库。4.14 三组既有合成片记录共出现 2,265 行 `BM not Ready`。日志数量随线程调度变化，并不表示有同等数量的丢帧。1.1 版已解决异步处理交回旧编号的问题，仍会在换池期间重复尝试取帧。这一节使用的 4.14 数据来自同机保留日志，未更改 B 槽。

厂商只提供了预编译的 `libcodec2_mtk_vdec.so`。原实现将换池和销毁都交给同一个清理过程，先把状态改为未就绪，再清空缓冲区、通知等待者和释放取帧锁。新参数在函数返回后才写入。后台线程可在此期间多次进入取帧流程，默认重试间隔为零。

[ARM64 适配](pool.S) 把两个调用入口分开。销毁时保留停止工作线程、清除状态与解锁的顺序。替换时保留取帧锁，清理仍然释放原有列表并通知等待者。新池的尺寸、用途、容量和状态在同一次配置写锁内发布，然后依次释放配置写锁、取帧锁，按原路径通知取帧线程。锁顺序与原取帧分支相同。初始容量为零，在首次发布参数前不能分配。没有增加固定延时或轮询，原厂取帧函数、就绪判断、分配策略、返回值和日志调用保留。

### 适用范围

- 只适用原库 SHA-256 为 `985a2986c30024aedec39f7674f71dbfd6022040e3cb9fb95b599bdf4b4290af` 的这台机型和配套 ROM。其他机型或版本须重新核对调用入口、寄存器、锁和状态转换。
- [打包工具](build-pool.py) 用 LLVM 的 `llvm-mc` 和 `llvm-objcopy` 生成六段共 172 字节的指令。模块不包含完整厂商库。[启动脚本](post-fs-data.sh) 只处理模块目录中的私有副本。修改后的库必须匹配 `ce6c31c9f960bbb4df375485c5fedb7418f32fa75b3d5d5d65364fa041786ed7` 才会挂载。系统框架库保持 1.1 版。厂商库哈希不符时跳过厂商适配。
- 离线校验使用 `python3 test/transition/verify-pool.py /path/to/original/libcodec2_mtk_vdec.so`。输入须为未应用模块的原库。构建框架源码补丁只包含框架侧的修改，1.2 版换池修复还需要本节的厂商适配。
- 重跑下方切换测试时，[脚本](../../test/transition/verify.sh) 要求格式切换次数、帧数、时间戳和 EOS 全部正确，同时检查解码服务进程、旧编号释放失败和未就绪错误。只核对帧数会漏掉这两类问题。

[1.2 版实机结果](../../results/250-ccodec-1.2.json) 包含五组同机对照。1.1 版在 40 次尺寸切换和固定尺寸对照中出现 1,754 行未就绪错误，1.2 版临时挂载和重启后两轮均为零。两轮合计解码 6,240 帧，时间戳与帧数检查通过。测试机重启后还用同一条 B 站视频验证画质切换、暂停、拖动和结束时的资源回收。覆盖范围限于本设备和本次测试的播放路径。

## 1.1 版的分辨率切换

在原厂 4.14 和 6.18 上使用相同的厂商解码库时，都能复现 `Release block id ... not found`。HEVC 切换画面尺寸时，厂商组件清空旧缓冲区表，异步后处理仍会交回上一段的块。两轮 B 站原片的事件顺序与合成片一致。所用的是同机 Android 17 加原厂 4.14 内核，并未测试整套 MIUI。

1.1 版在无加密、非隧道的 `c2.mtk.hevc.decoder` Surface 会话中读取 Annex B 基础层 SPS 的编码尺寸。已有画面且尺寸变化时，框架为旧序列排入一个带独立编号的空结束任务。仅在收到与该编号匹配的完成通知后，才重置解码组件并提交新序列。播放器继续使用原 Surface 和时间戳。内部的结束标记不会作为视频片尾上报。等待有一秒故障超时，超时会报错，不强制释放旧帧。重复相同尺寸的参数无需重置。没有改动厂商库、降低画质或过滤错误日志。

三组测试各在 960×720 与 1440×1080 之间切换七次，按无 B 帧、4 个 B 帧、8 个 B 帧的顺序执行。4.14 原环境分别记录到 28、33、42 次旧编号释放错误，6.18 配 1.0 版分别为 2、13、11 次。1.1 版三组全部为零。测试环境的框架版本和运行时调度有差别，不应从次数差值单独推断内核性能。两轮完整压力测试包含这三组、保留 14 帧的异步消费和固定尺寸对照。一共 80 次实际切换、6,240 帧，时间戳和片尾检查全部通过。

[1.1 版数据](../../results/250-ccodec-1.1.json) 包含重启后 B 站完整播放和暂停拖动两组实测。两轮均切到 1440×1080，旧编号错误均为零，退出后解码器实例与视频映射均归零。厂商取帧线程在初始化或换池时仍有短时 `fetchNewBlock:BM not Ready!` 日志。其出现次数单列，不计为旧编号释放失败。

### 重跑切换测试

构建需要 Android SDK 36、FFmpeg、ffprobe、x265、Python 3 与 JDK。仅使用合成测试片。使用单部空闲的 USB 测试机，测试期间不要运行其他播放器。

```sh
out=$(mktemp -d)
bash tools/build-instrumentation.sh transition "$out/transition.apk"
adb -d install -t "$out/transition.apk"
bash test/transition/verify.sh "$out/transition-results"
adb -d uninstall org.chopinlab.transition
```

[探针](../../test/transition/Switch.java) 校验尺寸、格式变化所在的帧、呈现时间戳和 EOS。[检查脚本](../../test/transition/verify.sh) 还检查解码进程、内部结束帧数、厂商分辨率事件和释放错误。探针主动释放输出以独立测试解码，实际显示效果另用 B 站和 SurfaceFlinger 验证。

## 1.0 版的真机回归记录

以下数据来自增加分辨率切换修复之前的版本。

[实测数据](../../results/250-ccodec.json) 包含实播、慢速消费和正常播放三个场景。B 站原片冷启动复播从 960×720 切到 1440×1080，连续覆盖的 90.061 秒内平均 30.00 帧/秒，P99 为 49.41 毫秒。最长 83.978 毫秒，15 个间隔超过 50 毫秒。统计按 SurfaceFlinger 同一视频层相邻快照有重叠的最长区间计算，排除了开头和退出时不相连的快照。没有据此推断整段零丢帧。

原版 1080p 曾在应用进程中观察到 328 个不同的同尺寸 DMA-BUF。修复后冷启复播在约每秒一次的 78 个非零样本中，中位数为 28，最高 35。通过文件描述符的 inode 去重，按当前格式和尺寸归类。该值是采样峰值。切换分辨率时厂商库仍打印 4 条 `Release block id ... not found`。正常播放和暂停后拖动进度两轮均到达 EOS，相关视频缓冲区在应用和解码服务侧均归零，ION 句柄回到播放前的 1，映射归零。尚未证明厂商日志的内部原因，保留原日志。

[媒体探针](../../test/media/SlowConsumer.java) 使用合成视频和普通应用 UID。测试有意持有输出，在输入停止至少一秒后释放，必须收到 EOS 和全部 180 帧。若未受限地增长到 64 帧则测试立即失败。此阈值只用于测试。HEVC、AVC 各 7 轮全部通过。常规播放用异步 PixelCopy 检查画面内容，避免读取第 15 帧阻塞解码线程。渲染回调与屏幕实际呈现分开统计。

```sh
bash tools/build-instrumentation.sh media /tmp/chopin-media-test.apk
adb -d install -t /tmp/chopin-media-test.apk
for track in hevc avc; do
    adb -d shell am instrument -w -e track "$track" -e stall 1 org.chopinlab.mediaprobe/.Probe
done
adb -d uninstall org.chopinlab.mediaprobe
```

常规帧率与旋转测试见[视频路径回归](../android-media.md)。测试覆盖了本次可复现的崩溃和帧堆积，未覆盖所有视频格式、DRM 及数小时连续播放。
