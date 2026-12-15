# chopin · Android 17 / Linux 6.18

面向国行 Redmi Note 10 Pro 5G（M2104K10AC，MT6891Z/CZA，8 GiB）的宿主内核实验。基于 Google [android17-6.18-lts](https://android.googlesource.com/kernel/common/+/3a182c7628ca5d85d08438b5772e0033a5a6b35a/) 6.18.67，KMI generation 6，4 KiB 页。仓库保存固定清单、补丁、驱动、构建及测试程序。原版源码按清单从 Google 获取。

### lab30 真机状态

**相机已能在真实硬件上完成内存映射，仍不能拍照。** 前摄通过 Camera2 打开和关闭测试。主摄成功打开并通过 YUV 格式检查，在 ISP 输出配置阶段失败。原厂相机服务默认关闭。详情见[硬件验证与限制](chopin/camera-memory.md)。

| 项目 | 结果 |
|---|---|
| GKI | Google Android 17 / 6.18.67。核对 [10,049 个必需符号](results/170-kmi.json)、[17 个结构布局](results/170-layout.json)、[48 个模块签名](results/170-signatures.json)。[30 个模块](results/170-imports.json)只使用稳定接口，包含新增的 M4U 和 SMI 驱动。 |
| DMA | 使用 MDP 侧 M4U1 和相机端口 416。[独立校验](results/168-mdp.json)覆盖映射和撤销。前后摄测试共[映射 76 个缓冲区](results/168-mdp-total.json)。 |
| 图像格式 | [8 组空白缓冲区](results/169-gralloc.json)的 96 个厂商查询结果与 B 槽一致。主摄最新一次实测[映射 107 个缓冲区](results/170-camera.json)，停止后没有残留句柄。 |
| 手机端启动 | [第 171 轮](results/171-onboard.json)使用本机专用第 8 版模块，17 秒内核对 12 个分区并选择 B 槽回退，第 31 秒自行激活 A。未重刷，USB 仍连接。 |

### lab29 真机状态

**修复相机关电后屏幕永久停止刷新的问题。** 旧版在第 889 帧冻结。新版在同一相机关电标志下，七次采样之间都继续刷新，完成 893 帧。测试窗口内没有新增分段超时，窗口前已有 7 次。详见[卡屏现场](results/158-display.json)和[回归记录](results/159-display.json)。

**相机还不能拍照。** 已在本机读到四颗传感器的芯片 ID，主摄和前摄已通过硬件待机和 [32 KiB 标定读取](results/162-camera.json)。诊断模式下 Android 能列出主摄和前摄。主摄在配置图像输出时因设备地址映射尚未接通，原厂相机进程会重启。日用配置默认不启动这项服务。[Camera2 测试结果](results/164-camera.json) · [适配说明和复核方法](chopin/camera.md)

第 164 轮基于 Google Android 17 的 6.18.67 内核。核对了 [10,049 个必需符号](results/164-kmi.json)和 [17 个结构的布局](results/164-layout.json)。通过内核内嵌证书核验了 [46 个首阶段模块的签名](results/164-signatures.json)，其中 [28 个仅依赖稳定接口](results/164-imports.json)。本机自编译版本未经 Google 认证。深度休眠、完整充电管理和视频硬件编解码仍待适配。

[第 165 轮](results/165-onboard.json)使用本机配对的第 7 版启动模块，从 B 槽发起一次 A 槽启动。17 秒内核对 12 个分区并设好 B 槽回退，第 30 秒由手机激活 6.18。测试时 USB 仍连接。[操作说明](chopin/onboard.md)

### lab28 真机状态

**原厂指纹服务已在 GKI 上连续两次成功打开 Goodix。** 设备树和驱动使用本机 MT6360 LDO1、GPIO14、GPIO15 和 SPI1 时钟。Android 系统接口、厂商模块选择和指纹控制驱动分别检查。[第 154 轮](results/154-fp.json)和[第二次启动](results/155-fp.json)均完成初始化。[手机端启动模块](results/155-onboard.json)在开机 31 秒完成激活，并启用调频。未测试个人指纹录入或解锁。详见[硬件适配记录](chopin/side.md)。

CPU 仍使用 2.0 / 2.6 GHz 上限和 1.7 GHz 互连。小核与互连共用供电调整至 900 mV 后，[同一 MyGoolApk 固定页](results/151-mygool.json)实测 77.15 帧/秒，未跟踪中位数 22 毫秒、P95 为 29 毫秒。[温度样本](results/151-rails.json)不足以证明改善发热。工作负载、温度和频率均会变化，仍按实验版使用。

第 154 轮的 [KMI 符号](results/154-kmi.json)及[结构布局](results/154-layout.json)与基线匹配。首阶段 45 个模块中，[27 个只依赖稳定符号](results/154-imports.json)。相机、完整休眠与原厂充电管理仍待适配。

### lab27 真机状态

**MyGoolApk 同页拖动从 27.34 提高到 77.54 帧/秒。** 关闭跟踪后，帧耗时中位数从 57 降至 23 毫秒，P95 从 65 降至 30 毫秒。B 槽原内核同页为 107.62 帧/秒、12 和 20 毫秒。新版首页一轮为 103.52 帧/秒，因内容不同不做横向比较。[对照方法与原因](chopin/cpufreq.md) · [固定页](results/149-mygool.json) · [实际首页](results/149-feed.json)

第 149 轮在手机上读到 A78 最高 2.6 GHz、A55 最高 2 GHz、互连 1.7 GHz。CPU 容量与原内核相同。触控 SPI0 改为在提交线程中分块收发。[实机记录](results/149-cpu.json)包含 4,096 次额外触控芯片状态读取。前一版在 SPI 超时后发生过内核异常，详见[触控记录](chopin/touch.md)。

开发版已撤下额外的 84°C 重启规则和测试限频，保留 ROM 温度等级、紧急保护和电池回退。[手机端自动激活](results/150-onboard.json)于开机 35 秒完成。启动时曾采到片上 102.2°C，记录到紧急降频及恢复。缺少完整的原厂充电和自适应功耗管理，仍是实验版本。[手机端使用说明](chopin/onboard.md)

第 149 轮 [10,049 个必需符号](results/149-kmi.json)和[检查的内核结构布局](results/149-layout.json)与基线匹配。44 个首阶段模块中，[26 个仅使用稳定接口](results/149-imports.json)。自编译版本未获 Google 认证。仅发布源码和脱敏数据。本轮跳过 Wi-Fi、通话和移动数据。

### lab26 真机状态

**固定 fb0 的 120 Hz 显示已在本机启动。** 采用帧结束中断、四段写入和有序同步信号。移动斜线测试的硬件采样里 [576 个帧周期完成 576 帧](results/142-display.json)，有完整拷贝记录的 540 帧没有写入超期。[系统显示设置](results/142-settings.json)的 500 帧有 5 帧卡顿。这些数据不能证明所有应用都能跑满或没有肉眼可见的撕裂。之前改变叠加器地址的两版有实屏异常，已撤回。详见[显示适配记录](chopin/scanout.md)。

**MyGoolApk 的复杂列表仍慢。** 同一偏好设置页关掉跟踪后，原内核的帧耗时中位数是 12 毫秒，第 142 轮是 57 毫秒。渲染线程的纹理上传明显变慢，大核也未随负载升频。详见[应用对照](chopin/mygool.md)。

Android 已能接收原厂固件的六路融合传感器数据，普通应用可播放 [1080p H.264 与 720p VP9](results/132-media.json)。当前使用软件解码。另见[传感器、灯光和本地视频](chopin/android-media.md)。相机、指纹和完整休眠仍待适配。没有测试 Wi-Fi、通话和移动数据。

第 142 轮 [10,049 个必需符号](results/142-kmi.json)和[已检查的结构布局](results/142-layout.json)与基线匹配。43 个首阶段模块里，[25 个只用稳定接口](results/142-imports.json)，仍有同构建模块依赖清单之外的接口。这是自编译内核，未获 Google 认证。原始设备备份和签名镜像留在本机。

### lab25 真机状态

**原厂传感器固件已在 6.18 上返回加速度样本。** [第 127 轮](results/127-nanohub.json)连续读到 123 条，三轴均值的模约为 9.79 m/s²。这一版是单次诊断，尚未把事件送给 Android 应用。详见[协处理器交接和模块依赖](chopin/nanohub.md)。

时钟共用代码移到签名模块后，[核心新增导出](results/127-imports.json)从 30 减至 14 个。Google 清单的 [10,049 个 KMI 符号](results/127-kmi.json)仍全部匹配。手机端启动模块和镜像成对使用，更新后需重新配对。

### lab24 真机状态

**已验证手机端完成 A 槽选择、回退设置和 6.18 激活。** 在匹配的 B 槽内，点击 BakaSU 的“Chopin · Android 17 / 6.18 启动控制”模块的“操作”会立即重启并尝试一次 A 槽。A 槽点击同一按钮只做检查。普通重启返回 B。安装和退出方法见[手机端启动说明](chopin/onboard.md)。

[第 121 轮](results/121-onboard.json)复用 lab23 的镜像，通过 ADB 调用管理器的模块操作。手机在开机 31 秒时自行激活，跨过 150 秒启动期限。USB 仍连接，没有实际拔线测试。该模块仅对构建时绑定的本机分区组合生效，更新内核后需要重新配对。

### lab23 真机状态

**主麦能收到两路扬声器测试音，振动芯片能按 Android 指令启动和停止，NFC 服务已与 ST21 通信。** [第 120 轮](results/120-rom.json)启动 39 个首阶段模块。[10,049 个 GKI 接口](results/120-kmi.json)及[已核对的结构成员位置](results/120-layout.json)保持一致。详见[硬件验证方法、读数和局限](chopin/handset.md)。

NFC 仍有短暂未应答，尚未用外部标签验证。主麦音质及马达手感尚未人工确认。相机、传感器和完整电源管理仍在适配。A 槽沿用电脑激活流程，普通重启返回 B。未测试 Wi-Fi、通话和移动数据。

### lab22 真机状态

**设置页滑动帧耗时中位数降到 6 毫秒，蓝牙已开启，普通应用可以通过系统音频服务向内置扬声器送出双声道 PCM。** [第 116 轮](results/116-rom.json)在 Android 17 上加载 34 个首阶段模块，SELinux 为 Enforcing。[GKI 清单](results/116-kmi.json)的 10,049 个接口全部匹配。最近几轮的[显示、蓝牙和音频数据](chopin/media.md)来自不同启动，尚未统一回归。

这仍是有人看护的实验版本。A 槽依赖电脑激活，普通重启返回 B。扬声器的实际听感、蓝牙配对未确认。相机、录音和完整电源管理仍待适配。没有在本轮测试 Wi-Fi、通话和移动数据。

### lab21 真机状态

**Android 桌面使用 Mali-G77 MC9 硬件渲染。** [第 111 轮](results/111-rom.json)已正常开机，音量键在输入框架中注册。设置页滑动的帧耗时中位数从 117 毫秒降至 23 毫秒，仍有卡顿。详见[图形适配、启动对照和限制](chopin/panfrost.md)。相机、音频、蓝牙和完整电源管理仍需适配。Wi-Fi 和蜂窝网络未在本轮测试。

### lab20 真机状态

**第 106 轮已在红米上启动 Android 17 和 6.18.67，Google ARM64 KMI 清单的 10,049 个符号全部匹配。** [接口与构建说明](chopin/gki-layout.md)列出了剩余结构变化。真机加载了 16 个首阶段模块，zRAM 约 3.24 GiB，SELinux Enforcing，Root 正常。B 槽保留原内核。当前仍使用软件渲染，音频和拍照等日用功能待适配。旧版本的能力记录按各自的构建区分，未在本轮逐项重测。

### lab19 真机状态

**Android 宿主已通过 USB 获得系统级 IPv4 网络。** EthernetTracker 将临时 `eth98` 识别为默认 Ethernet 网络，普通 Android UID 的 HTTPS 下载返回 200。测试应用已卸载，详见[Android 与来宾联网说明](chopin/guest-features.md)和[实测记录](results/99-android-ethernet.json)。

### lab18 真机状态

DroidSpaces 可以在启动时[指定 CPU 配额](chopin/guest-features.md)。真机验证了 1、2、4、8 核与双 vCPU KVM 同时计算。两个来宾的原生 OverlayFS 与 fuse-overlayfs 均完成读写和重挂。沿用 lab15 内核，USB 联网仍依赖电脑，掉线后需要重新连接。

### lab17 真机状态

**DroidVM 的 KVM 虚拟机和 DroidSpaces 容器已通过 USB 共享电脑的 IPv4 外网。** [五轮 HTTPS 下载](results/97-uplink.json)均与电脑端一致，冷启来宾并重新接通后仍通过。沿用 lab15 内核。Android 宿主自身仍无外网，Wi-Fi 和蜂窝网络尚未打通。见[启动、检测与关闭方法](chopin/uplink.md)。

### lab16 真机状态

**已验证从 A 槽 6.18 宿主回到 B 槽 4.14，再用一条命令重新进入 A 并启动原虚拟机和容器。** 这次往返未重刷镜像，两个来宾各自的 1 MiB 测试文件在两次重启后都通过了摘要校验。普通重启仍然回到 B。已安装且有匹配备份的设备可参考[操作与回退说明](chopin/reentry.md)。

| 验证 | 结果 |
|---|---|
| [两次重启与再次激活](results/96-reentry.json) | 12 个启动相关分区散列核对通过。再次进入 A 后的 31 次连续采样中，原应用和 Android 框架进程保持不变，跨过启动唤醒锁期限。随后单独冷启两个来宾，原文件与网络再次验证通过。 |
| [来宾能力](results/96-runtime.json) | 双 vCPU 硬件 KVM、4 GiB virtio 磁盘、virtio 网卡。两边通过文件同步、mmap、进程间通信、定时器、TUN 接口创建及 IPv6 回环。DroidSpaces 的内存上限为 512 MiB，PID 上限为 256。 |
| 网络 | 本地来宾双向 TCP 和 UDP 共五轮，ICMP 收到 20 个回复。仍未接通外网，未验证 USB 设备直通。 |

此版本复用 lab15 内核。CPU 保持常醒，仍有 Wi-Fi、相机、蓝牙等限制。

### lab15 真机状态

**已在 6.18 上启动原应用目录中的 DroidVM Alpine-KVM 和 DroidSpaces alpine-ds，并保持运行超过原先的六分钟限制。** [宿主模式](chopin/session.md)经启动检查和激活后没有固定结束时间。当前使用 A 槽，普通重启会回到 B 槽 4.14。该模式保持 CPU 常醒，服务于运行中的虚拟机，不能作为日用待机测试结果。

| 检查 | 真机结果 |
|---|---|
| [第 95 轮持续运行](results/95-host.json) | 使用原 qcow2、两个硬件 KVM vCPU、DroidSpaces 7.4.0。自检 35/35，SELinux Enforcing，su 返回 0。启动锁释放后监控继续运行，39 个分时采样均扫到完整屏高，控制槽散列复核通过。 |
| 来宾与容器 | 暂停虚拟机期间容器仍能计算。两边各 32 MiB 驻留数据跨过原有期限后摘要及进程身份不变。两轮双向 TCP、UDP 和 ICMP 通过。另一台八核 Linux 客机正常启动与关机。 |
| [逐核中断](results/95-level.json) | 常醒期间前后各 16 项电平回执检查通过，八核 PMU 两次通过。未主动触发挂起。 |
| [构建审计](results/session-audit.json) | 与 lab14 板级版本相比，10,394 个符号及 CRC 不变。相对基础 GKI 的差异仍在。[普通模式](results/session-qemu-nvhe.json)和[保护模式](results/session-qemu-protected.json)通过回归，后者 IOMMU 仍报错。 |

这台设备在本次启动中没有 wlan0，相机服务反复重启。蓝牙、基带和完整充电管理仍未通过。屏幕扫描计数不能替代实体面板的观感验证。不要将本实验当作日常手机固件。

### lab14 真机状态

**相同 boot 在红米上连续完成两次六分钟 Android 17 测试。** 内核接管了左右两块圆角图案缓冲区。两次启动共 111 次回读都与分配的地址相符，87 组启动采样和 20 个后续检查点均观测到双路完整扫描，未复现此前的卡死。结果只覆盖已采样的时间窗口，未验证实际面板观感或全天运行。

| 轮次 | 双路同步等待次数 | 开机全高扫描 | 后续全高扫描 | 按测试定时器唤醒 |
|---|---:|---:|---:|---:|
| [93](results/93-android-joint.json) | 1 | 41/41 | 10/10 | [3/3](results/93-dwell.json) |
| [94](results/94-android-joint.json) | 75 | 46/46 | 10/10 | [2/3](results/94-dwell.json) |

第 94 轮的第二次待机由[更早的 BOOTTIME 闹钟](chopin/suspend.md)唤醒。六次唤醒后均通过两边的双向网络验证。每轮都保留同一组 DroidVM 和 DroidSpaces 进程，并在后两次待机前后核验各自 32 MiB 的驻留数据。另有独立八核 Linux 客机与两者并发启动后关机。详见[第 93 轮](results/93-network.json)和[第 94 轮](results/94-network.json)。

根权限和应用授权、SELinux Enforcing、DroidSpaces 35/35、背光寄存器亮灭、八核 PMU 与逐核 IRQFD 均通过。用 `python3 tools/check-corner-runs.py 93 94` 对比两轮，详见[显示实验与失败对照](chopin/links.md)、[逐核检查](results/94-level.json)、[构建审计](results/joint-audit.json)。两轮仍各有两条 vsock PCI 确认警告。相机、蓝牙、完整充电管理和日用待机仍未通过。保留限时回退和看门狗。

### lab13 真机状态

**限时试验的电池停测线已分两档。确认仅由电池放电时为 50 °C，接入 USB 或供电状态无法确认时为 45 °C。** 从控制系统开测要求不高于 44 °C，挂起前要求低于 44 °C。片上停测线仍为 84 °C。未修改充电策略或系统热关机阈值。详见[供电判据与模拟测试](chopin/suspend.md)。

| 轮次 | 手机端电池峰值 | 供电档采样 | 测试定时器唤醒 | 显示 |
|---|---:|---:|---:|---|
| [86](results/86-android-gates.json) | 41.4 °C | 313 | [3/3](results/86-dwell.json) | 查明继承的 DSI_START 为 0x10001 |
| [87](results/87-android-strobe.json) | 42.9 °C | 324 | [2/3](results/87-dwell.json) | 完成一次视频停启，未恢复持续全屏扫描 |

两次六分钟实测都在 USB 下完成。没有把电池加热到 50 °C。第 87 轮第二次待机提前唤醒。[双核 DroidVM 和容器](results/87-network.json)与[独立八核 Linux 客机](results/87-android-strobe.json)完成并发测试，DroidSpaces 检查 35/35。两轮各有三次唤醒后双向网络校验。另见[裸机共享内存读回对照](chopin/level.md)和[显示对照](chopin/display-bus.md)。持续显示和充电管理尚未完成，仍须使用限时回退。

### lab12 真机状态

**在红米 6.18 上同时跑通 DroidVM 双 vCPU Alpine、独立八 vCPU Linux 客机和 DroidSpaces。锁屏亮灭时首次验证背光芯片的实际亮度变化。** 仍使用限时 A 槽镜像。日用启动、稳定显示、完整充电和无线外设仍在开发。

| 验证 | 结果和限制 |
|---|---|
| [逐核中断回执](chopin/level.md) | 相同静态程序在 4.14 的中途退出场景中 8 核都没有收到回执。第 82、83 轮的 6.18 在待机前和三次唤醒后都通过了两条路径。第 84 轮有两项前置检查未完成，见[分开统计的复测](results/84-level.json)。 |
| [进程与来宾](results/83-android-wrr.json) | 八核 Linux 客机在另一台虚拟机上启动后自行关机。已有的 DroidVM 和 DroidSpaces 进程保持连续，两者跨三次待机完成[网络和内存验证](results/83-dwell.json)。 |
| [显示总线](chopin/display-bus.md) | 第 83 轮调整了两个图层读取端口的权重，启动时 31/31 组均无欠载。第 84 轮在相同权重下仍然卡住。没有将该设置作为默认修复。 |
| [实体电源键和背光](results/84-android-luma.json) | Android 17 原灯光服务与 SELinux Enforcing 下的 LED 节点配合，背光寄存器按 0、511、0 变化，另有一次真实的电源键唤醒。此时图像扫描仍会失效。 |
| [构建](results/luma-audit.json) | 10,394 个导出符号和 CRC 相对上一板级构建未变。保留相对原始 GKI 的 CRC 差异。两种 QEMU 模式完成回归，保护模式的 IOMMU 仍未通过。 |

### lab11 真机状态

**第 80 轮在 Android 17 上实测了更晚触发的轻度和中度热响应，覆盖全部 17 个 LVTS 温区。** [五次系统回读与负载记录](results/80-android-rdma.json)确认前两档从 65、70 °C 调到 71、73 °C。重度及更高档位仍为 75、80、85、90 °C。六分钟监督脚本仍在片上 84 °C 或电池 43 °C 时中止。电池热响应、充电和内核保护均未改动。该配置只在选择 `--late-warnings` 的测试镜像上生效。

| 试验 | 结果 |
|---|---|
| [DroidVM 和 DroidSpaces](results/80-network.json) | 双 vCPU 硬件 KVM 和容器并发，容器自检 35/35。SELinux 强制模式，保留 root。 |
| [三轮待机](results/80-dwell.json) | 两次按测试定时器唤醒，一次提前唤醒。来宾进程保持连续，三轮双向网络校验通过。 |
| [显示对照](chopin/dwell.md) | 单独调整 RDMA 阈值、延迟启动相机服务均未消除显示欠载。两项诊断设置均默认关闭。 |
| [构建审计](results/rdma-audit.json) | 与上一个板级构建相比 10,394 个符号及 CRC 无变化。另有 [nVHE](results/rdma-qemu-nvhe.json) 和 [保护模式](results/rdma-qemu-protected.json) 回归记录。 |

仍限有人值守的短时启动。Android 热响应档位不代表 CPU 频率或性能增幅。日用显示、充电管理、蓝牙和相机仍未通过验证。

### lab10 真机状态

**第 76 轮在手机上运行 Android 17 达到 365.29 秒。同一组 DroidVM 和 DroidSpaces 进程连续通过三次定时 s2idle。** 这是受监督的六分钟试验，保留了唤醒锁和自动回退。显示欠载仍能复现，不适合作为常用启动镜像。

| 检查 | 证据 |
|---|---|
| [第 76 轮连续性](results/76-dwell.json) | 只启动一次应用虚拟机与容器。三个周期中系统计时分别暂停 4539、4247、4510 毫秒，每轮八核都进入 s2idle。Android 系统服务、虚拟机和容器未重启。后两轮在两个环境内各存放 32 MiB 随机数据，前后进程号与 SHA-256 均匹配。 |
| [客机与容器](results/76-network.json) | 双 vCPU KVM Alpine 与 DroidSpaces 7.4.0 并发，容器自检 35/35。应用虚拟机暂停约 886 毫秒时容器继续运算。三轮唤醒后均通过双向 TCP、UDP 逐字节校验和 ICMP 检查。 |
| [Android 与温度](results/76-android-flow.json) | SELinux Enforcing，su 返回 0，两个应用的 BakaSU 策略均授权。八核 PMUv3 在挂起前和最后一次唤醒后通过。手机端和电脑端片上峰值分别为 75.155 和 75.509 °C，试验内电池峰值 41.6 °C。 |
| [独立测试](results/70-scan.json) | USB 保持上电并在唤醒后重新枚举，KVM 客机在同一 vCPU 上保留执行状态。触控 A3，双路显示均正常。 |
| [构建审计](results/flow-audit.json) | 与 lab9 相比，10,394 个导出符号和 CRC 都未变化。相对原始 GKI 仍有 6798 项 CRC 不同。验证了[普通模式](results/flow-qemu-nvhe.json)和[保护模式](results/flow-qemu-protected.json)下的 QEMU 回归。保护模式下 IOMMU 仍有错误，未证明设备直通或机密来宾可用。 |

实验脚本现在允许电池不高于 42 °C 开测，挂起前要求片上温区全部低于 80 °C 且电池低于 42 °C。任一温区达到 84 °C 或电池达到 43 °C 即停测。内核、Android 温控和充电参数未修改。这些数字是短时试验的终止条件，不是持续使用的推荐温度。

**显示仍有间歇性故障。** 第 74 轮启动阶段 46 组采样均覆盖正常行范围，待机后仍可扫描。第 75 和 76 轮分别在第 42.20 和 44.76 秒附近首次检出异常，早于第 85 秒安排的应用虚拟机启动。两路 OVL 欠载与 RDMA 帧结束异常均被记录，DSI 视频仍在运行。延后启动客机不足以保证显示正常，尚不能归因给某个服务。见[实验方法和反例](chopin/dwell.md)。

### lab9 真机状态

**CSOT 触控在 6.18 进入 A3 正常运行状态，Android 读到了完整的按下和松开事件。DroidVM 和 DroidSpaces 也已在这个内核上跨宿主待机复测。** 仍限短时试验，实体面板可见性和连续刷新未验证通过。

| 验证 | 实测结果 |
|---|---|
| [第 67 轮独立诊断](results/67-scan.json) | 触控固件启动期间收到 3 次中断。读取项目标识并清掉首包后，状态从 A1 变成 A3。其后 3 次读数均为 A3。双路 540 × 2400 叠加器都选中 LK 预留画面，行距 4352。背光使能寄存器为 0x17，亮度值 1266。 |
| [第 68 轮 Android](results/68-android-scan.json) | 内核输入设备在 85 秒内上报了 50 组按下和松开事件，SYN_DROPPED 为零。未记录坐标，未用软件注入触摸。事件数不能证明每次都是预期操作，也未验证多指精度。alarmtimer 拒绝此次待机，虚拟机与容器网络传输未完成。 |
| [第 69 轮 Android](results/69-android-scan.json) | 同一启动镜像。系统挂起返回用时 4258 毫秒，单调时钟前进 41 毫秒。RTC 中断及八核 s2idle 计数均增加，USB 重连。触控待机前后均为 A3，本轮 85 秒内完整按下和松开事件为零。ADB 在 125.62 秒仍可用。 |
| [第 69 轮并发](results/69-network.json) | DroidVM 通过 KVM 运行双 vCPU Alpine，DroidSpaces 7.4.0 自检 35/35。宿主待机前后两个进程的 PID、启动时间都相同。恢复后文件校验与计算再次通过，双向 4 次 ping、1 MiB TCP 和 4800 字节 UDP 的数据校验通过。SELinux Enforcing，su 为 UID 0，两应用保留 root 策略。 |
| [构建审计](results/scan-audit.json) | 与 lab8 相比，10,394 个导出符号及其 CRC 不变。相对原始 GKI 有 6798 项 CRC 差异。[八核 QEMU 普通模式](results/tseint-qemu-nvhe.json)和[保护模式](results/tseint-qemu-protected.json)完成虚拟机、PMU、容器和 root 回归。保护模式仍报告 IOMMU 初始化失败。 |

第 69 轮独立监控最高片上温度 71.857 °C，电池最高 38.5 °C。保留 lab8 的温度停测线、唤醒锁和看门狗。Android 完成开机后，部分采样中左右 RDMA 行计数变化较少，未能证明待机前后都稳定送帧。当前没有完整的显示电源管理、背光调节、长期休眠或持续负载散热验证。蓝牙 HCI、相机缓冲分配问题仍在。详细方法见[触控与扫描输出](chopin/touch.md)和[待机对照](chopin/suspend.md)。

### lab8 真机状态

**Android 17 首次在运行 DroidVM 和 DroidSpaces 时完成了定时 s2idle 和唤醒。两者恢复后继续工作。** 这是保留 CPU、集群和 USB PHY 电源的短时试验。尚未验证日用深度休眠、长时间稳定性或持续负载散热。

| 验证 | 结果 |
|---|---|
| [第 60 轮独立诊断](results/60-suspend.json) | 八核均进入 s2idle。总用时 3999 毫秒，系统计时暂停 3978 毫秒。保留同一个 KVM vCPU，跨待机验证了寄存器、内存和执行位置。连接中的 USB 设备在唤醒后重新枚举。 |
| [第 61 轮 Android](results/61-android-idle.json) | 单独测试 Android，RTC 唤醒一次，系统计时暂停 4782 毫秒。八个核心在待机前后分别通过客机 PMUv3 周期计数器启停测试。 |
| [第 62 轮 Android](results/62-android-idle.json) | 网桥未及时就绪，错过待机窗口。两侧计算及应用级暂停恢复通过，但从虚拟机发起的 ping 失败，不记为网络通过。 |
| [第 63 轮 Android](results/63-android-idle.json) | 请求启动 DroidVM 后先确认网桥和 DHCP，再启动容器。宿主待机 4347 毫秒，其中 CLOCK_MONOTONIC 前进 41 毫秒，八核均进入 s2idle。RTC 中断增加一次，USB 约 5.6 秒后重新连接。SystemServer、SurfaceFlinger 和 watchdogd 均未重启。SELinux Enforcing，su 为 UID 0，两应用的 BakaSU 现有授权通过。 |
| [第 63 轮并发与网络](results/63-network.json) | DroidVM 的双 vCPU Alpine 与 DroidSpaces 7.4.0 的 alpine-ds 在宿主待机前后 PID 和进程启动时间相同。两端恢复后再次校验文件和计算得到 42，双向 4 次 ICMP 应答、1 MiB TCP 和 4800 字节 UDP 均符合预期。容器自检 35/35。应用级暂停约 877 毫秒时，容器继续工作。 |
| [构建审计](results/idle-audit.json) | 清单 58 个项目和 99 项配置核对通过。与 lab7 对比，10,394 个导出符号和版本 CRC 没变化。与基线 GKI 相比仍有 6798 项 CRC 不同。不能直接复用已有通用或 4.14 模块。 |

第 63 轮手机端监控读到的最高片上温度为 74.215 °C，电池最高 40.0 °C。脚本在片上 80 °C 或电池 42 °C 时停止，保留内核与 Android 温控。本轮 ADB 在开机 125.38 秒仍可用，随后脚本正常重启，两槽 boot 与原备份一致。待机由测试程序明确发起，自动休眠及充电管理仍需验证。未验证机密来宾或设备直通。触控在唤醒前后均停在 A1，手指操作、面板可见性、蓝牙 HCI 和相机仍待解决。

见[待机适配记录和复现步骤](chopin/suspend.md)。PMUv3 测试需在生成 ramdisk 时设置 KVM_PMU_TEST=1，QEMU 可设置 HOST_CPUS=8 REQUIRE_PMU=1。测试分别覆盖[普通模式](results/pmu8-qemu-nvhe.json)和[保护模式](results/pmu8-qemu-protected.json)，后者仍报告 IOMMU 初始化错误。另有[原机 4.14 对照](results/pmu-control.json)。

### lab7 真机状态

**同一份 6.18.67 内核在真机上完成了 Android 17 开机、KVM、DroidSpaces 和 root 验证，并注册了 CSOT 触控设备。仍限短时测试。** 本轮 Android 在运行到 123.37 秒时仍可通过 USB 检查，随后由脚本正常重启。两个 boot 分区均已恢复到原系统备份。

| 测试 | 结果 |
|---|---|
| [第 53 次独立诊断](results/53-touch-spi.json) | 真机 EL2 下运行八个 vCPU，逐核检查、irqfd、ioeventfd、重复脏页、容器资源限制和 BakaSU 接口通过。触控芯片 ID 与原系统一致，五段 SRAM 共 97,960 字节全部回读匹配，硬件 CRC 完成且错误位为零。最后一次采样为 A1，未观察到正常运行状态 A3。 |
| [第 54 次 Android](results/54-touch-android.json) | SELinux Enforcing，su 返回 UID 0，DroidVM 与 DroidSpaces 现有策略均已授权。Launcher 获得焦点。Android 将触控映射为 DIRECT，设备报告 10 个触点、1080 × 2400。18,534 次 SPI 传输无错误或超时。中断与实际按下计数均为零，实体屏幕显示和触控响应尚未证实。 |
| [并发与网络](results/54-network.json) | DroidVM 的 crosvm 通过 KVM 运行双 vCPU Alpine，DroidSpaces 7.4.0 的 35 项检查通过。虚拟机暂停时容器继续校验文件并得到 42，恢复后 crosvm 进程不变。双向 ICMP、TCP、UDP 校验通过。单独的 vsock 双向校验也通过，仍有两条 PCI 特性页警告。 |
| [普通模式](results/touch-qemu-nvhe.json)和[保护模式](results/touch-qemu-protected.json) | QEMU 回归覆盖八个 vCPU、容器与 root 接口。保护模式下 IOMMU 初始化报错，未验证设备直通或机密虚拟机。 |

参见[触控驱动和复现步骤](chopin/touch.md)。本轮使用保留的引导帧缓冲、CPU 软件渲染、看门狗和限时唤醒锁。17 个片上温区共采样 1,785 次，最高约 71 °C，电池最高 37.7 °C。未验证长期散热、充电控制、深度休眠或日用稳定性。蓝牙 HCI 初始化和相机缓冲分配仍有报错。仓库不含原厂固件、私钥或可直接刷入的手机镜像。

### lab6 真机状态

**Android 17 现在能识别 USB 供电，并通过温控服务读取电池温度。仍是限时实验版。** 只支持本次验证过的 8 GiB chopin、USB 外设模式及已有的 MT6359 和 BQ27Z561 硬件。MT6359 CHRDET 检测只读。此版本不改变电源路径、充电电压、限流或协议协商。

| 检查 | 证据和边界 |
|---|---|
| [第 48 次独立诊断](results/48-usb-input.json) | 固件提供的 MT6359 regmap 可读，三次均检测到接入。8 vCPU、irqfd、ioeventfd、重复脏页、DroidSpaces 35 项和限流均通过。 |
| [第 49 次 Android](results/49-usb-android.json) | 内核采集 96 次 USB 在线，开机完成后的两次 BatteryService 采样均为 USB 供电，PowerManager 报告 USB。开机早期的首组内核采样没有对应的 Framework 读数。未测物理拔插或协议协商，电池健康仍为未知。 |
| 电池与芯片温度 | 17 个 LVTS 区域和 BQ27Z561 的 battery 区域同时可见。最后一次温控服务实时测量与电量计均为 35.4 °C。原 ROM 的电池阈值保持不变。 |
| Root | SELinux Enforcing，su 返回 UID 0。开机完成后，经 BakaSU 只读接口确认 DroidVM 和 DroidSpaces 的现有 UID 均已授权。未以新安装应用测试首次申请权限。 |
| [第 49 次并发测试](results/49-network.json) | DroidVM 首次启动成功，双 vCPU 的 crosvm 暂停时，容器继续校验文件和计算，恢复后进程未变。双向 ICMP、TCP 和 UDP 均通过。单独的 vsock 来宾双向数据校验也通过，仍有两条 PCI 特性页警告。 |
| 运行时限 | 设备在第 123.51 秒仍完成开机并可通过 USB 检查。使用限时唤醒锁，未通过内核深度休眠测试。试验结束后已还原原系统的两个 boot 分区。 |

复现实验时，在 lab5 的打包选项中加入 `--usb-detect`，在 software-vendor.py 的参数中加入 `--battery-thermal`。这两项分别用于只读 USB 输入检测及框架上报电池温度。两者均需要前述板级驱动。需要独立编译目录时，可通过 KLEAF_OUT 指定绝对路径。测试用机上，test/ksu-grants.c 只允许已有 root 权限的进程按两个已安装应用的 UID 查询授权，编译时使用构建该内核的 BakaSU 源码根目录作为头文件搜索路径。

相比 lab5，lab6 没有解决蓝牙 HCI、相机分配器、Mali、实体面板、触控、长期充电与休眠恢复等问题。普通虚拟机的测试结果也不代表机密虚拟化或设备直通可用。[QEMU nVHE](results/usb-qemu-nvhe.json) 和 [QEMU protected hVHE](results/usb-qemu-protected.json) 回归均通过，后者仍报告 IOMMU 初始化失败。

### lab5 的 KVM I/O 测试

第 46 次和第 47 次试验使用和 lab5 相同的内核。第 46 次还使用相同的 Android 启动镜像。第 47 次改用独立的内存诊断环境，没有挂载用户数据。

- [第 46 次真机的设备通知与 vsock](results/46-kvm-io.json) 验证了 irqfd、ioeventfd 匹配与解除注册、重复脏页跟踪以及 vhost-net 和 vhost-vsock 的特性协商。由 DroidVM 附带的 crosvm 直接运行独立 ARM64 Linux 来宾，指定 KVM 和 virtio PCI。宿主与来宾经 vsock 各发送 131,072 字节并逐字节验证，双端成功退出。crosvm 记录了两条关于零值 ack_features 扩展页的警告。该测试未给原 Alpine 磁盘添加设备，也没有测量 vhost-net 的数据吞吐。
- [同轮 Android 采样](results/46-android.json) 和 [DroidVM 与 DroidSpaces 并发](results/46-network.json) 验证了开机、root 命令、电池、暂停与恢复、容器运行和双向 IP 通信。原 Alpine 环境的磁盘校验与新 vsock 测试相互独立。
- [第 47 次红米 protected hVHE](results/47-io-protected.json) 使用普通来宾验证了八核、设备通知、脏页记录、DroidSpaces 35 项及混合 cgroup 限流。内核明确报告 IOMMU 初始化失败。**不可据此运行机密工作负载**。能力查询中的 MAX_VCPUS 是接口上限，实际测试最多 8 个。该轮返回 ARM_EL2=0、ARM_MTE=0、ARM_SVE=0。
- [QEMU nVHE](results/io-qemu-nvhe.json) 和 [QEMU protected hVHE](results/io-qemu-protected.json) 使用同一份 6.18 宿主镜像和带有新测试的 initramfs。[1 至 8 个 vCPU 的 16 组回归](results/io-matrix.json) 逐组检查了中断、设备通知、脏页、逐核调度和容器运行。QEMU 的外层使用 TCG。另在 ARM64 开发机用原生 KVM 运行了独立的 vsock 测试。

**缓存对照。** 最初的裸机小程序在没有开启一级地址转换和缓存的情况下写共享页。红米宿主读取过第一份数据后，再次写同一地址有时仍读到旧值。单用屏障的 25 次对照中有 21 次读回不符。宿主在第一次读取后对那一行执行清理和失效，再让客户机写入，20 次及追加 80 次全部通过。脏页位图从 0 依次变为 2、0、2、0、4、0。修改仅涉及裸机测试工具。该对照无法证明普通 Linux 来宾存在同样的问题。

**复现。** 在受信任的专用测试机上，使用 `GUEST_VSOCK=1 tools/guest-kernel.sh WORKSPACE OUTPUT` 编译来宾，将生成的 Image 放入独立的工作目录后运行 `tools/vsock-ram.sh WORKDIR`。在工作目录执行 `sh /path/to/tools/vsock-test.sh qemu` 可用本地 ARM64 KVM 进行对照，要求 CID 17242 和 vsock 端口 48217 空闲。两端只交换固定测试数据。不要在有其他来宾使用该 CID 的主机上运行。

Android 试验使用单独的 DroidVM 运行时副本和程序生成的测试镜像。该手机没有桌面 Linux 的 /var/empty，测试按 DroidVM 配置使用单进程 crosvm，未开启设备进程的沙箱，SELinux 保持 Enforcing。只用于自己从固定源码生成的可信客机，不接入共享磁盘或外部网络。把工作目录复制到受控测试机的私有临时目录，设置 DROIDVM_LAB 指向副本，运行 `sh /path/to/tools/vsock-test.sh android`。在同一目录运行 `sh /path/to/tools/io-repeat.sh` 可做单独的重复性测试，输出应保持私有。设置 REQUIRE_IO=1 后，tools/qemu.sh 同时要求上述 KVM 设备测试全部通过。

**lab5 已在真机上读到电池电量、电压和温度，并验证 DroidVM 暂停和恢复。仍是限时实验内核。** 本版保留 6.18.67 / Android 17、原系统加密数据、SELinux Enforcing 和已有的 root 授权。运行时使用 simpledrm、Mesa softpipe 和限时唤醒锁。尚不能用于日常开机。

- [第 43 次独立诊断](results/43-gauge.json) 通过 I²C0 读取 TI BQ27Z561。三次容量均为 100%，电压 4.373–4.378 V，电池温度 33.1 °C。原 4.14 在此次试验前后分别报告电压 4.379 V 和 4.375 V，温度均为 33.2 °C。数值接近只用于合理性检查。
- [第 44 次 Android](results/44-android-gauge.json) 的内核读数有效，但 HAL 无权读取通用 sysfs 标签下的新节点。Android 报告未检测到电池。测试用 DroidVM 的虚拟网络也未就绪，此轮没有通过虚拟化并发测试。
- [第 45 次 Android](results/45-android-battery.json) 使用原有平台电池节点。Android 的 Health HAL 能通过已有 sysfs_batteryinfo 标签访问设备。三次电量、电压和温度同时匹配内核，USB 可用至 124.55 秒。没有添加 SELinux 例外。Android 仍报告 USB 未供电、健康未知，读取电量不等于已验证充电控制。蓝牙 HCI 和相机分配器仍有异常。
- [第 45 次并发检查](results/45-network.json) 在启动测试前保留并移走了隔离副本的旧运行时目录，原应用、磁盘及网络配置未更改。等待网桥和 DHCP 就绪后首次启动成功。DroidVM 的双 vCPU KVM 虚拟机暂停期间，DroidSpaces 仍完成文件校验与 Python 运算，恢复后 crosvm 进程不变。随后两端发起的 TCP、UDP 和 ICMP 全部通过。独立的八核 KVM 客户机在本轮也通过了逐核测试。

仅在 lab4 配置上显式添加 `--gauge` 才启用电池测量。打包时检查机型、I²C0 寄存器、时钟和电量计节点。试验独占 I²C0，经 FIFO 发出只读测量的寄存器选择字节，不使用 APDMA，不写充电设置。此配置下该总线的充电扩展和协议芯片没有被接管。请勿用于长期充放电。

`tools/lab-bridge.sh` 检查 A 槽试验中的专用 br-lab 网桥和守护进程，`tools/lab-pause.py` 使用 DroidVM 原有命令暂停和恢复隔离客户机，并在暂停时执行容器检查。两者都依赖本机已有的授权测试环境。此轮成功仅覆盖一次从干净运行目录启动，尚未验证所有重启后自动恢复情形。

### lab4 电源键与存储进展

**lab4 已在红米真机上完成 Android 17 启动、实体电源键响应和虚拟化网络测试。只用于有人看护的短时试验。** 试验使用限时 CPU 唤醒锁和带超时的 watchdogd。已恢复两个原始启动分区，实测系统为 PixelOS 17。实体面板是否正常显示、触控、深度休眠恢复、充电和部分外设仍未通过验收。请勿用作日常系统。

- [第 41 次诊断](results/41-power-key.json) 验证了 MT6359 按键注册和两个 IRQ、8 vCPU Linux 来宾的逐核定时器、DroidSpaces 35/35、Alpine 容器及 ksud 版本。以半核额度执行容器内计算，调度器实际限流次数从 0 增至 5。
- [第 42 次 Android 试验](results/42-android-keys.json) 中，Android 识别并启用 mtk-pmic-keys。软件 KEYCODE_WAKEUP 测试后，独立的物理按键中断累计增加两次按下、两次释放。PowerManager 记录了 power_button 休眠以及 WAKE_REASON_POWER_BUTTON 从 Doze 唤醒。内核深度休眠次数为 0。第 123.39 秒仍可通过 USB 核对开机状态。17 个片上测温点的最高值为 65.307 °C。
- [同次虚拟化复测](results/42-network.json) 中，DroidVM 首次启动报告网络操作正在进行，首次重试仍未成功。稍后在同次启动内再次启动，双 vCPU Alpine 虚拟机与 DroidSpaces 容器双向 ICMP、TCP 和 UDP 都通过，两边的文件校验及 Python 计算均通过，随后正常关闭。此试验内网不使用 Wi-Fi 或移动数据。未验证普通应用首次申请 root 的交互流程。
- 第 42 次在 Android 请求 F2FS 完整同步关机后进入了 UFS 缓存同步，日志未出现第 40 次的停止原因写入失败。普通卸载 /data 仍未成功，Android 使用 F2FS 关机 ioctl 收尾。内核日志记为 shell 请求重启，B 槽仍报告 Watchdog。单次成功不能证明所有重启时序都已覆盖。

复现 lab4 的受控试验需要 lab3 的技术条件，再为 pack-probe.py 加入 `--power-key`、software-vendor.py 加入 `--watchdogd --software-display-only`、stage-probe.py 加入 `--awake-trial`。请结合后文检查本机版本和设备树。没有发布设备私钥、原厂镜像或包含用户信息的日志。

### lab3 启动记录

**第 38 次真机试验已完成 Android 17 启动。当前版本只适合有人看护的短时测试。** 自编译 PixelOS 17 报告 sys.boot_completed 与 dev.bootcomplete 均为 1，SELinux Enforcing，su 查询返回 0。已挂载加密 F2FS 数据并完成检查点提交。SystemUI 与桌面启动器进程均在运行，桌面启动器获得应用焦点。原始日志、厂商固件、用户数据、签名文件和应用二进制不入库。

- [开机与显示记录](results/38-android-boot.json) 由同一台手机采集。约第 45.6 秒，Android init 开始处理 sys.boot_completed=1。17 个片上测温区均在 Android 框架中可见。561 个温度样本最大值为 71.025 °C。帧缓冲内容持续变化，尚未直接验证面板亮屏和触控。
- [并发记录](results/38-concurrent.json) 使用同一 boot 镜像及内核。独立的 8 vCPU Linux 测试先完成调度、计时与关机。随后 DroidVM 的 crosvm 运行双 vCPU Alpine 客户机，与 DroidSpaces 7.4.0 的 Alpine 容器同时执行校验与 Python 运算。DroidSpaces 自检 35 项全通过。两者均正常退出。使用已授权的本地测试环境与复制的 VM 磁盘，未确认管理器图形界面的新授权流程。
- 脱离上电监护前已恢复原系统的两个启动分区，并逐一校验。实验中仍有蓝牙 HCI、相机分配器和电话服务异常。图形栈使用 Mesa softpipe，尚未支持 Mali 加速。未完成持续负载、休眠、充电与机身温度验证。暂不提供日用刷机包。

### 网络和看门狗试验

[第 39 次真机启动](results/39-watchdogd.json) 使用 lab3 的内核和新增的 Android 试验配置。在 Android 中观察到 watchdogd 持有 /dev/watchdog，运行到 100.37 秒仍报告启动完成。此轮软件显示不启用依赖原厂 DDP 的画质增强服务。采集到 1,241 次片上测温，最高 63.596 °C。约第 104 秒 USB 断开，未取得最后一次看门狗采样。手动重启后，已确认返回 B 槽，并恢复两个启动分区。该次持久日志与第 38 次完全相同，不能用于诊断断开原因。不能据此判定休眠恢复和长时运行已通过。

[本轮的网络结果](results/39-network.json) 来自手机内部的两条独立虚拟网桥。第一次调用容器测试工具时本地路径错误，修正后在同一启动中重新运行。DroidVM 的双 vCPU Alpine 与 DroidSpaces 的 alpine-ds 各发起一次连接，每次双向校验 256 KiB TCP 数据和 1,200 字节 UDP 数据，共校验 1 MiB TCP、4,800 字节 UDP，4 个 ICMP 请求均获回复。测试前后确认任务并发，结束后确认两者停止。没有使用外部网络。该结果不代表手机 Wi-Fi 或蜂窝数据可用。

容器内读取到 512 MiB 内存、256 个进程上限和 0 字节交换额度。Android 把 CPU 控制器单独挂载在 /dev/cpuctl，容器里没有 cpu.max，在第 40 次试验中通过宿主 v1 路径读取了配额。[QEMU nVHE](results/hybrid-qemu-nvhe.json) 和 [QEMU protected hVHE](results/hybrid-qemu-protected.json) 分别重建了 v1 CPU 与 v2 内存、PID 的混合层级。两次均观察到每 100,000 微秒分配 50,000 微秒 CPU，运行 Alpine 计算时内核的限流计数递增。

- 设置 `ANDROID_CGROUPS=1` 后运行后文的 initrd.sh 和 qemu.sh 即可执行混合层级测试。保留原有 DS_BIN 和 ALPINE_TAR 等参数。
- `tools/lab-network.py` 接受 `--console` 和 `--container`。前者是运行 VM 内部命令的本地 Python 助手，后者为容器命令助手。各接收一条命令并返回标准输出。只适用于两端已有独立内网 eth0 地址的受信任实验环境。
- 只读实验文件系统可选 `--watchdogd --software-display-only`。watchdogd 使用 5 秒间隔与 25 秒余量，init 对本次试验设置 150 秒的服务上限。该限制无法保证机器休眠时能够唤醒。另有用于对照的 stage-probe.py 参数 `--awake-trial`，仅申请 210 秒 CPU 唤醒锁，未在第 39 次启动中启用。

[第 40 次真机对照](results/40-awake.json) 使用 210 秒的 CPU 唤醒锁，系统进入 Doze，内核成功休眠次数为 0。USB 仍可在第 122.17 秒读到开机完成。两次采样确认同一 watchdogd 进程打开 /dev/watchdog，17 个测温点最高 62.440 °C。通过 ADB 请求重启，B 槽启动完成，原版两个 boot 哈希均已还原。此轮没有验证休眠恢复。关机期间发现 UFS 下线后仍在写 F2FS 的停止原因。

[第 40 次并发复测](results/40-network.json) 显示，首次在开机完成前启动网络检查时，虚拟机的 ping 未通过。开机完成后重新启动两侧环境，在第 80.78 至 88.25 秒间双向通信通过。宿主 /dev/cpuctl 中的 CPU 配额和周期均为 100,000 微秒。它们表示一个 CPU 的时间额度，不能推断 CPU 亲和性或严格的性能保证。

### 关机及电源键实验

在 Android 的 F2FS 完整同步关机 ioctl 返回前，等候异步停止原因写入完成。测试脚本 `tools/f2fs-test.sh` 需要一个新格式化、未使用的 128 MiB F2FS 普通文件。QEMU 只对内存中的副本执行关机测试。单核模式下，原版和修复版各三次均在 ioctl 返回时读到更新后的两个超级块。该测试未复现真机下线时序。

可选 `--power-key` 使用 [MT6891-Mainline 的设备树](https://github.com/MT6891-Mainline/linux/blob/db705ec9e0791ddf3792f6dcd66daa8e9ae55f40/arch/arm64/boot/dts/mediatek/mt6893.dtsi) 对照实机引导树，使用已经初始化的 PMIC wrapper。保留固件长按复位配置。仅读取电源键功能位和 IRQ 注册信息，未读取按键事件。

### 启动完成的试验条件

[第 37 次](results/37-watchdog.json) 选择 B 为下次启动槽后，开机动画仍在运行时发生看门狗复位。第 38 次使用相同的 LVTS 内核和只读 EROFS，并通过 stage-probe.py 的 `--no-bootanimation` 选项跳过动画，保留 Android 原有启动完成检查。该轮在运行约 68 秒时由测试机请求重启。内核日志记录了 shell 重启，B 槽系统报告的硬件启动原因仍为 Watchdog，复位来源还需要复核。

本次实验使用 VARIANT=chopin。打包器启用 `--io --mitee --rpmb-readonly --trial-watchdog --bootfb --lvts`，软件镜像启用 `--lvts --no-lineage-charge`，首阶段 init 启用 `--trial --native-bpf --graphics --no-bootanimation`。原始分区镜像、签名材料与经本地构建验证的 Android 依赖仅保存在实验机。

试验槽启动时 misc 默认只读，无法向 Android 报告成功。工具 `tools/next-boot-b.py` 整理了本机使用的监督流程，仅针对本次机型、版本、Boot HAL 顺序和最后一次 A 槽试验状态。需要提供完整试验镜像和已校验的 B 槽备份，默认只检查。显式选择 `--select-b` 时，通过标准 BootControl 接口选择 B 并读回确认，让 Android 在 A 槽自行提交存储检查点和启动状态。该工具不会设置启动成功标记。提取结果时，`tools/display-proof.py` 核对镜像、Framework 状态、测温与控制槽回退，`tools/android-proof.py` 单独核对并发运行的两个工作负载。

### 显示与温度传感器适配记录

[第 24 次真机测试](results/24-chopin-fb.json) 在 8 GiB 样机用 simpledrm 注册了 1080 × 2400 的 fb0。测试程序向顶部 96 行写入色条，读回比对并恢复原内容。fb0 的影子缓冲区每行 4320 字节，LK 显示层每行 4352 字节。此次同时通过双核 KVM 客户机、DroidSpaces 35 项、Alpine 容器和 ksud 版本查询。内核报告显示内存已被保留，simpledrm 继续完成注册。读回成功仅证明缓冲区可写，面板是否显示、背光和触控都还需要独立验证。

显示功能只在打包选项 `--bootfb` 下启用。打包前须在本机核对 LK 的显示层和 ramdisk 窗口。内核还会检查机型、DT 标记和预留内存范围。其他机型或内存布局不可直接套用。没有移植 Mali 或完整的 MTK 显示驱动。

第 25 至 29 次试验逐步换用只读 EROFS、AOSP framebuffer HWC、legacy gralloc 和相应的 libui。SwiftShader 在 SELinux Enforcing 下无法执行其 JIT。第 29 次改用 Mesa softpipe，HWC 与分配服务启动，SurfaceFlinger 在创建 384 × 384 的 RGBA 纹理时退出。温控和相机服务仍报错。图形栈只在试验 ramdisk 中加载，未改写 vendor 分区。

`tools/softpipe.sh` 使用 Android 构建树中的 Mesa 提交 875160ed32cc5bc32777fa04870a0a57ed38c987、NDK r27、Meson、Mako、Ninja 和 patchelf。仅为 arm64 的 gralloc.default 线性缓冲区实验准备，未启用 LLVM。需要先设置 ROM 指向已编译的 PixelOS 源码树，NDK 指向工具链根目录。该脚本的参数为独立的输出目录。

[第 30 次试验](results/30-graphics.json) 增加了 Softpipe 的线性文件映射支持。Android 报告了 HWC display 0，SurfaceFlinger 仍在创建纹理时退出。回到 4.14.357 后使用同一套 Mesa 库做对照。独立进程中的 384 × 384 和 1080 × 2400 线性缓冲区通过渲染、逐像素比对及行尾填充检查。联发科分配的硬件缓冲区导入失败。两套分配器的布局有区别，尚未确认 6.18 的失败原因。

在匹配的 Android 源码根目录，以和 legacy-ui.py 相同的命令清单运行 `python3 /path/to/tools/egl-test.py /path/to/libui.commands /path/to/softpipe/egl`。将生成的 egl-import 与该目录下的 Mesa 动态库、匹配的 libdrm.so 放在手机独立测试目录，仅对该进程设置 LD_LIBRARY_PATH 指向此目录。参数 `--linear` 和 `--padded` 使用专用 memfd，省略参数则走系统 AHardwareBuffer 分配器。测试不改系统图形服务。

[第 31 次](results/31-ashmem.json) 和 [第 32 次](results/32-linear.json) 试验保留 SELinux Enforcing。该设备的 vendor API 等级为 30，gralloc.default 仍用 ashmem 字符设备。改用 libcutils 验证ashmem 与固定大小的 memfd 后，SurfaceFlinger 与 system_server 在三次采样中保持相同 PID。原分配器试图自行打开 fb0，系统拒绝了该操作。第 32 次将分配与最终写屏分开，只有 HWC 打开 fb0。Android 启动了开机动画服务，但四次帧缓冲读回均为同一纯色。system_server 正在等待温控服务，不能据此认定屏幕可用。

工具 `tools/linear-fb.py` 接收同一 arm64 vendor gralloc.default 的四条 Soong 命令（gralloc.o、framebuffer.o、链接和 strip）及输出目录。目标文件为 graphics/linear/gralloc.default.so。独立 EGL 测试增加了 `--ashmem`，并检查 fd 对应的确实是字符设备。

温控实验将 [MT6891-Mainline 的 LVTS 驱动](https://github.com/MT6891-Mainline/linux/blob/db705ec9e0791ddf3792f6dcd66daa8e9ae55f40/drivers/thermal/mediatek/lvts_thermal.c) 和配套绑定移植到 ACK。仅在诊断打包时显式传入 `--lvts` 才加入测温节点。Android 试验还需为 software-vendor.py 传入同名参数。仅声明片上温度，未移植电池温度、机身热敏电阻或主动调频散热。此配置只用于短时实验。

[第 33 次真机测试](results/33-lvts.json) 使用上述 LVTS 补丁。17 个传感器各读取三次，均有变化，范围为 38.830 至 45.010 °C。该次为独立诊断环境，8 核在线，EL2 nVHE、双核 KVM Linux、DroidSpaces 35/35、Alpine、ksud 版本、UFS、MiTEE 版本查询、USB 枚举与帧缓冲读写通过。无内核 panic 或 WARN。测温数据仅验证传感器可读且有变化，绝对准确性、主动散热与休眠恢复尚未验证。

[第 34 次](results/34-android-lvts.json) 真机 Android 已能注册 IThermal 服务，system_server 在等待依赖旧内核 sysfs 节点的 Lineage 充电扩展。标准 Health 服务与该扩展相互独立。

[第 35 次](results/35-android-frames.json) 为软件渲染按需编译着色器，试验用的只读配置通过 `--no-lineage-charge` 省略当前没有内核支持的 Lineage 充电开关和快充扩展，标准 Health 服务仍注册。Android 框架报告温控就绪，17 个区域均返回数据，短时最高测得 67.542 °C。SystemUI 进程启动，系统请求启用显示屏。四次不同的 fb0 内容抽样得到 65、63、68、70 种颜色。还没有实体屏幕或桌面可用的证据。约第 61 秒仍未观察到开机完成。蓝牙 HCI、相机分配器和基带服务仍有异常。重启后 USB 曾断开，重连后已确认 B 槽完成启动，并将 A、B 两槽的 boot 分区与原备份逐一校验。工具 `tools/display-proof.py` 默认要求记录完整，显式使用 `--allow-pending-return` 可以记录尚未核实回退的试验。

[第 36 次显示与虚拟化测试](results/36-android-combined.json) 使用第 35 次的同一份试验镜像。红米上的独立 Linux 来宾已用 8 个 vCPU 完成逐核定时器、进程调度和 PSCI 关机。随后在本轮 Android 启动中，[DroidVM 与 DroidSpaces 并发](results/36-concurrent.json) 通过，DroidVM 使用两个 KVM vCPU。DroidSpaces 自检 35/35，两个工作负载分别校验文件与 Python 结果后停止。窗口管理器报告 launcher 获得应用焦点。试验中的 misc 只读状态使标准引导检查点无法提交，系统以 Checkpoint commit failed 为由重启。此轮未观察到 sys.boot_completed。重启后正常返回 4.14，两个 boot 分区均与备份一致。

[并发实测](results/22-chopin-concurrent.json) 在同一次 6.18.67 启动中运行了 DroidVM Alpine-KVM 和 DroidSpaces alpine-ds。DroidVM 运行原应用的守护进程及 crosvm，控制台客户端只改了隔离运行目录，测试盘是原 qcow2 的副本。记录到 /dev/kvm、VM 和两个独立 vCPU 的文件描述符。DroidSpaces 7.4.0 检查 35/35。两边的文件校验和 Python 运算均通过，执行前后确认同时运行，随后分别关机和停止。该轮运行试验内核。未从应用图形界面启动，未验证交互式 Root 授权。

控制台测试依赖原有的已授权调试环境、已安装的管理器以及应用数据。设备原先即允许 ADB 以 UID 0 运行，su 命令的成功不单独证明普通应用可获授权。tools/android-proof.py 读取独立测试目录、实际打包的 boot.img 和 Image，校验内核载荷并输出允许公开的结果。工具不上传文件。

[第 23 次真机测试](results/23-chopin-android.json) 使用 VARIANT=chopin，源码提交 cc6e27d。已移除内核中的定时重启和试验跟踪代码。使用带回退保护的实验 ramdisk，在已授权的 USB 调试环境复测了双 vCPU 的 DroidVM 与 DroidSpaces 并发、两个文件校验、计算、F2FS 数据卷和 su。最后由主机在来宾关机和容器停止后主动重启，恢复了已知可用的两个原始启动镜像。第 23 次试验没有出现 sys.boot_completed=1，不能用于无人值守运行。OP-TEE 仅接入了原设备启动所需的只读 RPMB 场景，未测试新密钥注册等需要写入的场景。

### 已知限制

- 运行中的 Android 使用软件包原有权限，USB 已授权，图形界面交互式授权仍待验证。
- MTK 图形合成器未找到可用 DRM 显示管线。SurfaceFlinger 无可用 EGL 配置，Zygote 和关联进程反复重启。此为早期的原厂图形栈测试结果。后续的试验进度见上文。电池和机身温控尚未适配，不应做持续负载测试。
- 没有确认 6.18 版的基带、Wi-Fi、蓝牙、NFC、相机、音频、触摸与传感器可供 Android 使用。原 4.14 的闭源模块不能直接复用。受保护来宾的 IOMMU 隔离也未就绪。
- 系统服务测试通过临时环境完成。运行时文件和原始分区不公开。KernelSU 管理器、DroidVM、DroidSpaces 和 ELF 依赖从本机已安装的版本取得。

## MiTEE 兼容实验

本分支的 --mitee 选项仅适用于已确认 tee_type=1 的 8 GiB 国行 chopin。它使用 xiaomi,chopin-mitee 独立节点和该机固件的静态共享内存接口，保留 LK 创建 /firmware/android 的路径。驱动检查机型、启动标志、no-map 保留区、固件回复、内存类型、大小和边界。它不加载可信固件，不改变通用 linaro,optee-tz 设备的协商流程。默认让引导固件继续管理看门狗。只有显式指定 --trial-watchdog 才使用内核看门狗驱动，并指定 90 秒的首次打开等待期限。

[真机诊断记录](results/12-chopin-mitee.json) 证明设备注册、标准 TEE_IOC_VERSION 查询、双核 Linux KVM 及 Alpine 容器均通过。查询只能证实内核传输接口可用，Android 密钥服务和文件加密需另行测试。仅允许在具备回退手段的开发机上测试。

[第 13 次试验](results/13-chopin-keyservice.json) 中 tee-supplicant 已能启动，仍未进入 zygote。[第 14 次试验](results/14-watchdog.json) 将看门狗交给内核后，MiTEE 版本查询、双核来宾、容器、USB 都正常。[第 15 次试验](results/15-chopin-android.json) 在 Android 启动后记录到 Keymaster 会话返回 [TEEC_ERROR_TARGET_DEAD](https://github.com/OP-TEE/optee_client/blob/master/libteec/include/tee_client_api.h)，随后该进程退出。该轮的 60 秒定时重启任务按预期运行。试验中只统计请求类别、返回状态和进程等待点，不记录请求内容。

[第 16 次试验](results/16-chopin-rpc.json) 查到可信应用加载请求成功，首次 [RPMB 请求](https://github.com/OP-TEE/optee_os/blob/master/core/include/optee_rpc_cmd.h) 返回 0xffff0006。[第 17 次试验](results/17-chopin-rpmb.json) 注册了只读的厂商接口，服务尚未发起有效读取。仅在 trial 或 chopin 构建中显式选择 --rpmb-readonly 才会绑定测试设备，使用系统原有的 SELinux 策略，仅允许原厂 tee-supplicant 进程查询传输上限、计数器和读响应。驱动没有密钥配置和数据写入功能，不打印数据包。

[第 18 次试验](results/18-chopin-keystore.json) 补齐旧平台的两个启动介质与传输上限属性后，Keymaster 首次成功建立会话，但初始化后第一次计数器请求失败，vold 报 INVALID_KEY_BLOB。按原驱动的做法只对 SCSI UNIT ATTENTION 添加有限次重试。[第 19 次真机记录](results/19-chopin-fbe.json) 确认确实发生了该事件。重试后读取成功，加密数据卷的 F2FS 挂载、用户 0 初始化和 ksud post-fs-data 均通过。网络组件读到为 4.14 旧平台配置的 5.10.239，netd1shot 随后收到 SIGABRT。

tools/stage-probe.py 的 --trial --native-bpf 试验在第一次切换到 Android 系统根后，使用只读的内存副本移除旧产品配置中的 ro.bpf.kver_override。磁盘上的 product 不变，Android 原有的网络自检保持生效。

## 实验记录

| 环境 | 已观察结果 | 边界 |
|---|---|---|
| 原 PixelOS 17，4.14.357 | 真机 KVM API 12、vCPU 返回 42。DroidVM Alpine-KVM 及 DroidSpaces alpine-ds 文件校验、Python 计算通过。SELinux Enforcing，BakaSU 正常。四类传感器、GLES、Vulkan、AVC/HEVC 编解码通过 | 新挂载 API、IPv6 NAT 缺失。音频只测试了打开输出流 |
| Google 原版，QEMU virt | nVHE、protected 模式均完成 KVM_RUN | 缺少 PID、IPC 和用户命名空间，容器要求不满足 |
| [第 1 次真机](results/01-chopin.json)，device | 原有 v2 容器、DTB 和 DTBO 交给 LK，成功进入 6.18.67，CPU 0–7 上线。DroidSpaces 7.4.0 自检 35/35，子进程在新 PID 空间为 1，隔离挂载成功，自动返回原系统 | 测试槽保留 gz 和 gz-log，全部 CPU 从 EL1 进入，KVM 不可用。两个 interconnect debugfs 警告。此轮未运行 Alpine、Root、存储和 USB 探针 |
| [QEMU virt](results/02-qemu.json)，root | KVM_RUN 读回 42，管理器附带的 ksud 查询得到 35308。DroidSpaces 启动 Alpine，验证文件读写和计算后停止 | 外层为 QEMU TCG。这个结果不证明真机 EL2、Android su 或硬件可用 |
| board，[nVHE](results/board-qemu-nvhe.json) 和 [protected](results/board-qemu-protected.json) | 两种模式均通过 KVM 指令、Linux 6.18.67 来宾启动、定时器、fork、PSCI 关机、DroidSpaces 35 项、Alpine 读写及 ksud 查询，内核警告数为零 | QEMU 不包含手机 UFS、USB 和电源硬件 |

**第二轮真机**　[测试结果](results/03-chopin-nvhe.json) 来自同一台 8 GiB 手机。用相同签名的 PixelOS 17 整包完成另一槽的固件配套并验证后，以单次启动方式测试 A 槽。8 个 CPU 都进入 EL2，nVHE 模式工作。KVM API 12、MMIO 写回、Linux 来宾定时器和 PSCI 关机均通过，DroidSpaces 35 项及 Alpine 容器读写、启动、停止通过，ksud 返回 35308。UFS 单队列识别和 USB 资源窗口存在问题。本次未进入 Android 桌面。

**存储和 USB**　启用 MediaTek 单队列兼容设置并拆分 MTU3 MAC、IPPC 寄存器窗口后，[真机 UFS 测试](results/04-chopin-ufs.json) 识别 sda、sdb、sdc 并读取 4096 字节扇区上的 GPT 签名。[第一次 protected 测试](results/05-chopin-protected.json) 中 ksud 等待随机数初始化超时。采用匹配板级接线的 T-PHY 补丁并延长查询超时后，[复测](results/06-chopin-usb.json) 在同一次真机启动中确认了 USB ACM 枚举、UFS、KVM Linux 来宾、DroidSpaces Alpine 和 ksud 接口。该轮使用提交 396917b 构建的内核。

**隔离限制**　真机 protected hVHE 报告 IOMMU 驱动初始化失败，能运行普通来宾，不可用于机密工作负载。尚未验证设备直通和受保护来宾的隔离性。

**PixelOS 17**　[第一阶段记录](results/07-chopin-mount.json) 确认五个文件系统均挂载成功，其中 vendor 使用 EROFS，其余为 ext4。实验机已有的顶层 vbmeta 关闭了哈希树验证，本项目没有修改该标记。这次 Android 测试在挂载后按设计重启。KVM 已初始化，/dev/kvm 在第一阶段尚未出现。[使用 Android 原控制器名称的 nVHE 复测](results/08-chopin-udc.json) 通过了来宾、容器、ksud、UFS 和 USB 枚举。

**Android 第二阶段**　[60 秒实验内核的真机记录](results/09-chopin-stage2.json) 显示 init 已运行第二阶段，vold 与 keystore2 开始启动。tee-supplicant 退出，vold 等待 keystore2，未见 zygote。日志约 30 秒处中断，未观察到预定的 60 秒重启标记。设备自动返回 4.14。

**暂勿刷入 experiments/mitee**　分支同时试用了通用 OP-TEE 客户端、MiTEE 设备树和看门狗驱动。实机未在规定时间内返回 USB。物理重启后，pstore 与之前的日志 SHA-256 相同，故没有把旧记录当成该轮结果。已恢复并校验 A 槽备份。main 恢复了第 8 份记录使用的板级配置和设备树。后续只应在有本地恢复手段时分别做单变量测试。没有修改可信固件、加密策略或密钥。

**1 至 8 个 vCPU 的独立测试**　[6.18 宿主在 QEMU 中的 16 组测试](results/therm-qemu-vcpu.json) 使用第 33 次真机测试的同一份宿主内核，外层为两核 Cortex-A76 TCG，内层运行自编译的 ARM64 Linux 客户机。分别测试 nVHE 和 protected hVHE。逐核绑定子进程，等待定时器，检查返回码 42 和 CPU 编号，再执行 PSCI 关机。每组均检查 ksud、DroidSpaces 35 项及 Alpine 容器的数据读写和停止。protected hVHE 均报告 IOMMU 初始化失败，不能运行机密工作负载。另有 [ARM64 电脑通过原生 /dev/kvm 运行同一客户机的八组记录](results/arm-host-vcpu.json)。两组结果用于检查测试程序和虚拟化路径，手机上的运行记录另列。

使用与下文诊断相同的 GUEST_IMAGE、DS_BIN、ALPINE_TAR、KSUD_BIN 和 RECOVERY_ABI 路径，在仓库根目录导出这些变量后运行 `tools/guest-matrix.sh local/therm/Image local/matrix`。原生 ARM64 开发机可以运行 `python3 tools/arm-host.py local/vm/Image`，仅使用自己编译的受信任测试客机。测试固件未提供联网和共享磁盘。

**双核来宾**　用第 8 份记录的 Image 分别在 QEMU [nVHE](results/dual-qemu-nvhe.json) 和 [protected](results/dual-qemu-protected.json) 下创建两个 vCPU。来宾父进程固定在 CPU 0，子进程在 CPU 1 上完成定时唤醒，并将退出码 42 传给父进程。[红米双核实测](results/11-chopin-dual.json) 在同一内核上完成了上述测试，DroidSpaces 35/35、Alpine 读写、ksud 查询、UFS 和 USB 也都通过。第 8 份记录为单 vCPU 对照。GUEST_VCPUS 默认为 1，设为 2 时请重新制作 initramfs。

JSON 中的布尔值表示有没有观察到相应的成功标记。未执行的探针也会显示 false。哈希来自本次打包使用的 Image。诊断 init 自身为 UID 0，不能据此推断 Android 应用能获得 Root。只有运行中的 Android 授权、su 及应用回归都通过，才算完成迁移。

## 构建

推荐在独立的 Linux x86_64 工作区执行。需要 repo、git、Python 3.12+ 和可访问 Google 源码服务的网络。构建前保留充足磁盘空间。清单固定 58 个项目，构建取其中 54 个，跳过本目标不用的 Fuchsia SDK、VMM、LTP 和 U-Boot。工具链固定 clang-r596125 和 Rust 1.91.1.p4。Kleaf 采用默认不盖时间戳模式，版本字符串包含 maybe-dirty。

```bash
work="$HOME/chopin-ack"
tools/sync-base.sh "$work"
tools/build-gki.sh "$work/kernel"
VARIANT=device tools/build-gki.sh "$work/kernel"
export BAKASU_SRC="$work/BakaSU"
VARIANT=root tools/build-gki.sh "$work/kernel"
VARIANT=board tools/build-gki.sh "$work/kernel"
VARIANT=chopin tools/build-gki.sh "$work/kernel"
```

每次只在同一工作区运行一个目标。脚本校验固定版本，构建期间临时修改 common，退出后还原。强制中断后请先检查 git status。输出位于工作区的 kernel/out/chopin-变体名。保存 Image、配置和 Module.symvers 校验值。

- **base** 保留 Google 配置，作为差异对照。
- **device** 开启容器命名空间、IPv6 NAT、nftables、vhost-net 等。启用 IPC_NS 后模块化 Rust Binder 需要两个 IPC 符号，补丁按配置条件作 GPL 导出。
- **root** 内置固定版本 [BakaSU](https://github.com/Baka-SU/BakaSU/tree/ee6f4c6d95aceb355856382e933b796e32df47d1)，编译时注入固定版本元数据供 Kleaf 沙箱使用。未启用 SUSFS。外部模块方案在原版符号裁剪下缺少依赖，采用内置构建。
- **board** 增加 MediaTek UFS、USB、T-PHY 和必要的时钟门控。保留固件设置的父时钟与供电状态，关闭与只读 debugfs 冲突的可写 interconnect 测试客户端。设备树部分在打包时选择。

- **chopin** 增加设备树显式选用的只读存储接口。内核不含 trial.c 重启任务和密钥服务诊断。打包试验时仍要求 --trial-watchdog 和受控的 Android 实验 ramdisk。

定制变体沿用 Kleaf GKI 目标，保留 MODVERSIONS、签名及符号裁剪。它们属于定制 ACK。base 与 device 导出同名符号中有 6798 项 CRC 不同。厂商 4.14 模块以及通用预编译 GKI 模块均不能假定兼容，需要逐项重编和验证。

## 验证

测试分两级。test/kvm.c 直接运行一段 AArch64 代码并检查 MMIO 写回。test/guest/linux.c 为可信的本地 Linux 测试镜像提供一个或两个 vCPU、192 MiB RAM、GICv3 和只输出的串口。测试来宾不接触任何磁盘或网络。来宾 PID 1 验证子进程通过定时器唤醒并返回 42，然后利用 PSCI 关机。

Linux arm64 可直接用 GCC，x86_64 请安装 aarch64-linux-gnu-gcc 和对应静态 libc。需要 cpio、gzip、binutils、QEMU arm64。所有私有输入放在被忽略的 local 目录。仅测试 KVM 时可省略 DS_BIN 和其他可选变量。

```bash
# 在编译机上编译独立的 KVM 来宾，再将生成的 Image 放入测试机的 local/vm/ 下
tools/guest-kernel.sh "$work/kernel" "$work/guest-out"
mkdir -p local/vm
cp "$work/guest-out/arch/arm64/boot/Image" local/vm/

export GUEST_VCPUS=2
GUEST_IMAGE=local/vm/Image DS_BIN=local/droidspaces ALPINE_TAR=local/alpine.tar.gz \
  KSUD_BIN=local/ksud RECOVERY_ABI=local/abi tools/initrd.sh
export REQUIRE_GUEST=1 REQUIRE_DS=1 REQUIRE_ALPINE=1 REQUIRE_KSU=1
for mode in nvhe protected; do
  MODE=$mode LOG="local/$mode.log" tools/qemu.sh "$work/kernel/out/chopin-board/Image"
done
python3 tools/proof.py local/nvhe.log "$work/kernel/out/chopin-board/Image" \
  --expect kvm linux_guest guest_shutdown droidspaces ksud alpine alpine_stopped
```

- DS_BIN 为静态 ARM64 [DroidSpaces](https://github.com/ravindu644/Droidspaces-OSS) 程序。可选 Alpine 压缩包需要包含 ./bin/busybox、musl 和 /etc 下的版本、用户、组文件。容器测试限制 64 MiB、32 个进程，网络模式 none。
- KSUD_BIN 为已验签管理器 APK 的 lib/arm64-v8a/libksud.so。RECOVERY_ABI 需要对应 Recovery 的 system/bin/linker64 和 system/lib64 下的 libc、libdl、liblog、libm、libc++。
- 真机 Android 回归设置 ANDROID_SERIAL 和 ANDROID_NDK_HOME 后运行 tools/android-tests.sh。需要已授权 Root 的 adb shell。
- tools/backup.sh 只备份启动相关分区。打包诊断还需本机 /sys/firmware/fdt 保存为 local/phone/live.dtb，Android 源码树里的 system/tools/mkbootimg、external/avb/avbtool.py 及与模板匹配的本地实验签名文件。tools/pack-probe.py 使用 --slot a 或 --slot b 选择同槽模板和 DTBO，--io 启用板级设备树。脚本只接受本次机型布局，校验引导头、内存、保留区、DTBO 叠加、AVB 和回读结果。它不会刷写手机。AOSP 测试密钥只适用于实验，不提供生产级信任保证。

## 参考

[Google Kleaf](https://android.googlesource.com/kernel/build/+/refs/heads/main/kleaf/docs/kernel_config.md) · [KMI](https://source.android.com/docs/core/architecture/kernel/stable-kmi) · [Android A/B](https://source.android.com/docs/core/ota/ab/ab_implement) · [chopin UFS、USB、时钟参考](https://github.com/CtaNgH/MT6891-Mainline/tree/2b42959a92714b38d409076b4369cf07cf3fd82b/src/patches) · [MT6891-Mainline](https://github.com/MT6891-Mainline/linux/tree/db705ec9e0791ddf3792f6dcd66daa8e9ae55f40) · [Hwhmi 6.18 参考](https://github.com/Hwhmi/android_kernel_6893-6.18beta/tree/1269b57aae1869c5390ceb16ee29f629171a6e22)

## 单次 Android 试验

额外的 VARIANT=trial 为受控实验构建，调度一个 60 秒后执行的内核重启任务。早期初始化、硬件看门狗或关机回调可能使其无法按时执行。它不能用于日常开机。tools/stage-probe.py 从已编好的同版 Android 树中复用 recovery init 的 Soong 编译、链接和 strip 命令，输出目录和原系统产物分离。默认在完成第一阶段挂载后重启。--trial 仅适用于实验机的 A 槽，先检查 KVM sysfs 和 misc 分区名称，并将该分区临时设为只读，避免在测试中把试验槽确认为启动成功。它会影响正常的启动确认流程。任何单次试验均需要另一个可启动槽和可用的恢复手段。

tools/audit.py 可比较 board 与 base 的输出目录。[配置检查](results/board-config.json) 同时校验 58 个版本和 83 项板级配置。重复使用缓存得到过相同哈希，重新编译 base 和 device 时配置及符号表相同，Image 与 vmlinux 哈希发生了变化。未实现逐位可复现构建。

### 超时与单项对照

tools/qemu-restart.sh 以 trial 的未压缩 Image 为参数，在 QEMU 中让 PID 1 一直等待，检查内核定时重启是否实际发生。带 OP-TEE 支持的试验内核在 virt 平台上等待 61.522 秒后执行了重启任务。[单项实验分支](https://github.com/csbxd/chopin-gki-6.18/tree/experiments/split-boot) 将设备树拆成基线、仅绑定 TEE、仅绑定看门狗三份。已比对其内核、ramdisk、启动头及叠加前后的设备树。QEMU 没有手机的可信固件和 MTK 看门狗，以上两项验证都无法确定上次真机未能返回的原因。
