# K10A CSOT 触控试验

只适用于实测的 8 GiB chopin 和 `dsi_k10a_42_02_0b_dsc_vdo`。引脚与固件由原机 DTBO 及 LK 传入的面板参数确定。触控协议参考这台手机的 Xiaomi MT6893 内核中 Novatek 的 GPL 驱动 `drivers/input/touchscreen/NVT36672c`。原厂 4.14 实测新旧两个识别地址都对应 0c:726603，运行时固件版本 11，传感器矩阵 16 × 36。

## 诊断记录

- [第 50 次](../results/50-touch-spi.json)仅选页读取，三次返回全高。此时没有下发触控固件。
- [第 51 次](../results/51-touch-spi.json)按原厂顺序复位并打开引脚输入，三次读数均不符合型号表。驱动在写 SRAM 前退出。
- [第 52 次](../results/52-touch-spi.json)沿用第 51 次的内核和固件，只增加片选建立、保持和空闲时间。首次读取即命中型号。五段开头各八字节回读正确，等待固件就绪超时。这一版没有完整校验 SRAM。
- [第 53 次](../results/53-touch-spi.json)改为每次最多写 24 字节并逐块回读。芯片报告 CRC 标志 04，五段校验通过。最后一次状态采样距固件启动约一秒，状态 A1。前一版会在此状态超时，新版允许在 A1 且版本与矩阵匹配时注册输入设备。不能由此推断触控已完成校准。
- [第 54 次](../results/54-touch-android.json)同一内核进入 Android。抓取到内核日志时早期记录已被覆盖，因此只报告该次直接观测的驱动绑定、SPI 计数、Android 映射和事件，未沿用独立诊断的固件读数。系统进入 Doze 后映射为 DISABLED，软件唤醒后为 DIRECT。未观察到手指按下。

## 复现条件

在受控工作目录准备原机自带的 `/vendor/firmware/novatek_nt36672c_k10a_fw02.bin`。请保留在私有目录，不要提交提取的固件或打包后的镜像。程序只接受已验证的运行固件，拒绝其他面板和工厂测试版本。

```sh
cc -O2 -Wall -Wextra -Werror -fsanitize=address,undefined test/touch.c -o local/touch-test
local/touch-test
fw=local/novatek_nt36672c_k10a_fw02.bin
python3 test/touch-fw.py "$fw"
tools/touch-ramdisk.sh local/probe.cpio.gz "$fw" local/probe-ts.cpio.gz
```

在 lab6 的打包参数中加入 `--touch`，并指定新生成的 `--ramdisk local/probe-ts.cpio.gz`。Android 测试需对原有的限时 Android 启动包单独执行上面的固件追加步骤，并保留唤醒锁、看门狗和自动回退。请勿把诊断 ramdisk 当作 Android 系统启动包。

SPI0_B 使用 GPIO 168–171，触控中断使用 EINT 19 上升沿。保留固件的时钟选择，按 208 MHz 上界设置分频与片选时序。仅使用 FIFO。SRAM 数据来自固定固件的 ILM、DLM、头部和两段覆盖区。芯片运行后，原系统的第二个校验寄存器对应头部 CRC，因此报告把硬件错误位和最初 DLM 的比对结果分开保存。驱动没有写闪存、调整供电、操作屏幕复位引脚或导出原始寄存器接口。

主机测试使用合成报文。输入设备注册、Android 输入映射和实际手指按下分别记录。没有手指按下事件时，不能据此认定触摸、滑动或多指操作可用。尚未支持息屏手势、异常恢复或长期休眠。

## lab9 的显示和校准对照

- [第 64 轮](../results/64-scan.json)按隔离应答位判断，跳过了显示寄存器读取。开机超过十秒后解绑并重新绑定 SPI 驱动，再次下载相同的易失性固件，仍然是 A1。由此不能将问题归结为加载过早。
- [第 65 轮](../results/65-scan.json)读取 MT6893 的总线请求位和应答位。三组隔离请求为零，部分应答位仍置位。按原厂电源驱动的释放语义检查请求位，另保留电源域、整组隔离及门控检查。两路 RDMA 行号均有变化。原先只检查普通叠加器，未找到首层画面。
- [第 66 轮](../results/66-scan.json)加入双层叠加器，确认左右取图位置。独立试验曾按厂商流程置 DSI_EN，写前已有视频数据，写后仍读回零，触控也未改善。已在后续版本移除此写入，保留只读采样。不能单凭这个位判断有无视频。
- [第 67 轮](../results/67-scan.json)在触控固件启动前配置 GPIO19 和上升沿中断，恢复厂商读取项目标识后的事件页，丢弃首包，待验证固件版本和矩阵后才允许上报输入。首包不符合常规触摸报文格式。后续观测到 A3，未触发二次加载。多项改动同时生效，无法单独归因给某一项。

在 lab8 参数上增加 `--scanout-check --light-check`。独立诊断的 `TOUCH_REPROBE=1` 仅适用于 `SLEEP_TRIAL=usb-freeze`，只在状态仍为 A1 且固件留在私有 ramdisk 时执行一次。I²C6 的临时驱动只选择 LM36273 的状态、配置和亮度寄存器，不写入背光值，不控制偏压。该配置独占这条总线，没有接管其余外设。

Android 端可在测试启动后使用 `tools/scanout-check.sh`，读取系统运行时间、待机次数、触控状态和显示统计。每次采样读取 100 次 RDMA 行计数，约覆盖 60 毫秒。对每一路要求行号变化超过十次且至少回绕一次，再核对两路地址、像素行距、DSI 高速视频状态。此门槛用于比较不同启动阶段，不能由此推算帧率。两次 Android 试验均观察到启动后部分采样低于门槛，详见报告的 display_path_samples。

`test/touch-count.c` 是独立 ARM64 计数程序。只读名为 NVTCapacitiveTouchScreen 的 SPI 输入设备，忽略坐标，不抢占设备，不注入事件。只统计 BTN_TOUCH 按下和释放配对以及 SYN_DROPPED，时间窗为 85 秒。每次记录按原样保留，不把不同启动中的触控与待机证据合并为同一轮。
