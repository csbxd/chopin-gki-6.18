# MT6893 无线驱动实验

仅用于 8 GiB 的国行 chopin。默认构建不带此移植。只给已有匹配固件和校准数据的手机打包，不分发校准数据、签名密钥、固件或启动分区。

## 来源与配置

采用 [MT6891-Mainline 的 MT6893 连接驱动](https://github.com/MT6891-Mainline/linux/tree/db705ec9e0791ddf3792f6dcd66daa8e9ae55f40/drivers/misc/mediatek/connectivity) 作为源文件。Android 宿主、网络栈及工具链仍来自仓库锁定的 android17-6.18-lts。先在本地准备上游 Git 克隆和空的归档输出路径，示例环境变量分别指向本仓库、上游驱动仓库、Kleaf 工作区和 BakaSU 源码。

```sh
export CHOPIN_WLAN_TAR="$PWD/chopin-connectivity.tar"
git -C "$DONOR" archive db705ec9e0791ddf3792f6dcd66daa8e9ae55f40 \
  drivers/misc/mediatek/connectivity drivers/misc/mediatek/clkbuf drivers/misc/mediatek/include \
  > "$CHOPIN_WLAN_TAR"
export KLEAF_OUT="$PWD/kleaf-wlan"
VARIANT=chopin BAKASU_SRC="$BAKASU" bash "$PROJECT/tools/build-gki.sh" "$KERNEL" "$PWD/wlan-dist"
```

工具先检查归档摘要，在构建期间加入 Conninfra、Gen4m AXI 和 MT6359 电源支持。cfg80211 与 rfkill 都内建，Kleaf 的预期模块列表相应移除 rfkill.ko。保留原有 CFI、UBSAN、模块签名、KVM 和 BakaSU。移植来源的显示通知和 EMI MPU 兼容实现仍有限制。部分厂商代码保留字段边界和缺少函数声明的编译警告，尚待处理。

## 设备树与启动

在[常醒宿主](session.md)参数基础上给 pack-probe.py 加入 `--wlan`。用同一台手机的 LK 树复核两个动态保留区、五路 VCN 电压约束、16 个寄存器窗口、双中断和供应关系。只接管这五路电源。原有的 Wi-Fi 固件后缀为 1a_1，驱动请求来自本机 /vendor/firmware 的文件。校准由 Android 的 wlan_assistant 经 /dev/wmtWifi 写入，开关由 Android 控制。

## 首次真机记录

第 100 轮已绑定 wlan 平台驱动，conninfra_loader 返回 0，wlan_assistant 提交 6156 字节，WMMCU、Wi-Fi 和补丁固件请求返回 0。开机约 27 秒进入 PHY 校准时，UBSAN 检测到 wlanSendPhyAction 中的数组越界并触发内核 panic，手机自动返回 B 槽。该轮镜像不可用于日常启动。后续版本改用柔性数组，校验校准记录、共享内存范围、信道和收发描述符。

第 101 轮通过 PHY 校准和 N9 固件加载后，在能力列表的零长度数组上触发 UBSAN。第 102 轮正常启动 Android，完成宿主激活，出现 wlan0、wlan1 和 p2p0。主动扫描返回 31 个接入点，其中 25 个在 2.4 GHz、6 个在 5 GHz。重新选择已保存网络后，在发包统计的 DHCP 选项路径触发 UBSAN，约 192.7 秒自动回到 B。记录分别见 results/100-101-wireless.json 和 results/102-wireless.json。最新改动把 BOOTP 选项改成柔性数组，并为 DHCP、UDP、IPv4 和接收选项增加长度检查。连接与互联网传输仍待真机复核。
