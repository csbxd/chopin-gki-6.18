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
