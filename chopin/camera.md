# K10A 相机适配

本机的 4.14 对照系统在 Android 相机服务里报告 6 个设备，其中 3 个对普通应用可见。本文分别记录物理传感器、原厂服务枚举和出图状态。判断是否可拍照需要验证相机打开、缓冲区队列和连续帧。

## 物理连接

以手机实际合并 DTBO 后的设备树和配对的 4.14 源码为准。对应的内核提交为 `bad4c12c509245c807837f9b1b909edc31d9c7af`。此处的编号采用原厂总线编号和七位地址。

| 位置 | 传感器 | I²C | 地址 | 实读芯片 ID | 复位 GPIO |
|---|---|---|---|---|---|
| 主摄 | OV64B40 | 2 | 0x10 | 0x6442 | 145 |
| 前摄 | OV16A1Q | 4 | 0x10 | 0x1641 | 131 |
| 微距 | GC02M1 | 8 | 0x37 | 0x02e0 | 130 |
| 超广角 | IMX355 | 8 | 0x1a | 0x0355 | 144 |

[第 156 轮](../results/156-camera.json)逐个启动传感器。检查 2,496 MHz 时钟源、24 MHz 主时钟、1.8 V 的 VCAMIO 和两颗 WL2866D。第二颗的屏幕供电位保持不变。每次只打开一组电源，读取芯片 ID 后恢复时钟和电源，并回读验证。未读取个人照片或标定 EEPROM。原厂服务当时无法初始化 SENINF。

## 接收器

[第 157 轮](../results/157-receiver.json)加入 `seninf` 和 `kd_camera_hw` 接口。Android 的 ueventd 分配原有属组和 SELinux 标签。原厂服务两次查询寄存器范围，随后两次请求 40 KiB 的接收器区域。电源状态寄存器显示 MDP 已开，CAM 仍处于断电隔离状态。驱动返回 `-EHOSTDOWN`，没有访问断电的总线。

新版模块按原厂 `clk-mt6885-pg.c` 的顺序开关 CAM，检查两份电源状态、SRAM 应答、四次互连握手及 SENINF 时钟。启动时默认关闭探测。必须通过一次完整的供电往返，随后才允许原厂相机进程使用两个固定大小的寄存器窗口。仅限 64 位配套接口，拒绝可执行映射和额外窗口。最后一个引用释放时归还时钟并关电。驱动不接管显示、RAW 或 IOMMU。

[第 158 轮](../results/158-receiver.json)完成两个窗口映射。原厂服务读出四组真实芯片 ID 并取走四份能力表。枚举过程中，ArcSoft 双摄标定调用 Neuron，`libapusys` 报设备不存在并中止了进程。Android 最终没有注册相机。服务停止后，驱动回收全部引用，两个供电周期都结束在断电状态。

## 相机关电时显示冻结

[现场记录](../results/158-display.json)中，两次检查都停在 3,438 个刷新中断和 889 帧，合成器提交返回 `-ENODEV`。触控 SPI 读数从 4,684 继续增加到 4,902，未见通信错误。手机已用 B 槽恢复。

按原厂电源控制顺序，CAM 在 MM 互连的请求值先变为 `0x15`，最终变为 `0x3f`。DIS 也使用该寄存器的第 0、1 位。早期的显示交接检查只要见到这两位中的任何一位就永久停止刷新。现让引导显示和运行时呈现共用[同一判定](chopin-disp-bus.h)。只在低六位完整匹配上述 CAM 动作时区分这两个共用位。独立显示位、完整隔离应答、时钟门控和电源状态仍各自检查。

测试用临时应用绘制横跨两条显示路径和四个复制区域的移动竖条。用[设备侧检查](../test/camera-display.sh)在 CAM 供电往返和原厂服务启动、停止前后采集七次计数。[主机分析](../tools/camera-display-proof.py)逐段要求硬件中断和提交完成数都有增加，并要求最终重新出现曾触发卡屏的 `0x3f`。计数不能替代肉眼验证。

## 复核

[第 159 轮](../results/159-display.json)在同样的关电标志下，七个采样点之间都有新中断和新帧。总共完成 893 帧，其中最后一段完成 141 帧。测试开始时已有 7 次分段等待超时，所有采样中均为 7。分析器原先用从开机起累计为零判断测试期间是否超时，已改成分别报告累计和本次增量。启动阶段的超时原因仍待查。

仅启用主摄和前摄后，[原厂服务](../results/159-receiver.json)向 Android 注册 2 个普通设备，进程在检查期间保持稳定。供电和时钟已回收，手动启动的服务已停止。此配置未加载双摄标定所需的 APU，仍缺场景参数和相机数据通路。

## Android 客户端

[第 160 轮](../results/160-camera.json)用同一个临时 APK 在 B 和 A 上读取 Camera2 公布的静态特性。主摄最大 JPEG 和 YUV 均为 4624 × 3472，方向为 90 度。前摄均为 2304 × 1728，方向为 270 度。两者与 4.14 一致。B 上应用获取了 6 个 ID，和系统报告的 3 个普通设备是两个计数。

应用尝试打开主摄，在收到 `onOpened` 的回调中立刻请求关闭。尚未创建图像输出，原厂进程就因缺少 IMEM 图像内存接口而中止。随后已停止服务。标定设备有 10 次打开，原厂请求传感器上电失败，实际标定读取为零。这个结果不能作为相机可用的证明。

## 传感器初始化

初始化序列从两颗 OV 驱动的固定版本提取。I²C 控制器只允许配套总线、地址和初始化表内的三字节写入，以及主摄的易失性 PDC 区域。校准 EEPROM 仅接受固定地址宽度的组合读取。驱动不会发送启动图像传输的命令。开关由相机服务的文件引用持有，正常关闭及服务退出都要释放时钟和各级电源。相机服务在新版本中仍默认关闭。

以下测试在开发机上运行。传感器描述表的生成器校验[原厂输入文件摘要](../tools/camera-table-sources.json)，只取指定四个驱动的静态属性。运行前应以实际路径设置变量，并使用尚不存在的输出文件。

```sh
python3 test/camera-wiring.py "$STOCK_LIVE_DTB" "$MERGED_DTB"
python3 test/camera-id.py
python3 test/camera-domain.py
python3 test/camera-abi.py
python3 test/camera-bus.py
python3 test/camera-standby.py
python3 tools/camera-metadata.py "$VENDOR_IMGSENSOR" "$NEW_HEADER"
cmp "$NEW_HEADER" chopin/chopin-sensor-info.h
python3 tools/camera-standby.py "$VENDOR_IMGSENSOR" "$NEW_STANDBY"
cmp "$NEW_STANDBY" chopin/chopin-sensor-standby.h
tools/build-instrumentation.sh camera "$TEST_APK"
```

实机日志只汇总枚举数量、错误码、时钟和供电读数。仓库不包含原厂相机二进制、镜头标定内容或用户图像。
