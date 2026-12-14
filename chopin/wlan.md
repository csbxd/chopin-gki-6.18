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

第 101 轮通过 PHY 校准和 N9 固件加载后，在能力列表的零长度数组上触发 UBSAN。第 102 轮正常启动 Android，完成宿主激活，出现 wlan0、wlan1 和 p2p0。主动扫描返回 31 个接入点，其中 25 个在 2.4 GHz、6 个在 5 GHz。重新选择已保存网络后，在发包统计的 DHCP 选项路径触发 UBSAN，约 192.7 秒自动回到 B。记录分别见 results/100-101-wireless.json 和 results/102-wireless.json。

第 103 轮（包含 BOOTP/DHCP 柔性数组与长度校验修复）成功完成 5 GHz 关联、DHCPv4、IPv6 SLAAC、85 MB+ 双向传输、彻底断电重初始化与休眠唤醒，且扫描路径内存拷贝告警消除；但开启 SoftAP 时在 `mtk_cfg80211_vendor_acs` 触发 `MSG_P2P_ACS_REQUEST.arChannelListInfo[1]` UBSAN 越界。第 104 轮系统审计并修正了 `wlan_drv_gen4m` 与 `connfem` 中多处 `[0]`/`[1]` 假柔性数组（覆盖 SoftAP ACS/信标更新、P2P 扫描/NoA、20/40 MHz 共存帧、Wi-Fi 6 RNR、802.11k RRM、WPA3 RSNX、TX 功率控制表及 `cfm_container`），并通过辅助机验证多模式 STA 与双向 SoftAP，但在停止 5 GHz SoftAP 时观察到 `cfg80211_disconnected` 对 `NL80211_IFTYPE_AP` 触发 `net/wireless/sme.c:1356` 内核告警。第 105 轮为 `gl_p2p_kal.c`、`gl_kal.c`、`gl_init.c` 中的 `cfg80211_disconnected` / `cfg80211_connect_result` 补齐 STA/P2P_CLIENT 接口类型校验。

第 105 轮实机验证（见 results/105-wireless.json，KMI 符号较基线零变动）：冷启动自动连回已保存 Wi-Fi；普通 Android App UID（10224）经 `wlan0` 校验为 `VALIDATED` 并通过 HTTPS 下载 SHA256 核对；IPv4/IPv6 26 MB 外网下载（74–85 Mbps）与局域网双向 16 MB 传输 SHA256 一致；彻底关闭 Wi-Fi（含后台扫描）再上电 2 秒自连、休眠零丢包；配合辅助机验证 2.4 GHz/5 GHz Wi-Fi 6（11ax）下的 WPA2、WPA3-SAE、WPA3-Transition、Open、OWE 共 5 种 STA 模式，以及 chopin 自身 2.4 GHz/5 GHz WPA2/WPA3-SAE/Open SoftAP（5 GHz AP 需通过国家码配置允许发射）与 STA+SoftAP 并发共享外网，全程零内核 `WARNING` / UBSAN / FORTIFY 告警。
