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

## 复核

以下测试在开发机上运行。传感器描述表的生成器校验[原厂输入文件摘要](../tools/camera-table-sources.json)，只取指定四个驱动的静态属性。运行前应以实际路径设置变量，并使用尚不存在的输出文件。

```sh
python3 test/camera-wiring.py "$STOCK_LIVE_DTB" "$MERGED_DTB"
python3 test/camera-id.py
python3 test/camera-domain.py
python3 tools/camera-metadata.py "$VENDOR_IMGSENSOR" "$NEW_HEADER"
cmp "$NEW_HEADER" chopin/chopin-sensor-info.h
```

实机日志只汇总枚举数量、错误码、时钟和供电读数。仓库不包含原厂相机二进制、镜头标定内容或用户图像。
