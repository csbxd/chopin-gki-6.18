# Android 17 GKI 接口与首阶段模块

第 106 轮在第 105 轮已验证的机型上更换了 A 槽 boot。保留 Android 17 的用户数据和原版 B 槽。引导程序使用 v2 镜像头，设备模块和 DT 仍要随本机启动包一起打包。镜像、设备树转储、固件和签名密钥均不上传。

## 接口核对

使用与 Google 相同的清单、工具链和 4 KiB arm64 目标编译原版及改版。原版生成的 STG 与同一提交的 gki/aarch64/abi.stg 相符。第 106 轮[清单检查](../results/106-kmi.json)覆盖全部 10,049 个符号。保留每个符号的提供模块、CRC、导出类型及命名空间。清单外仍有 10 个 Rust 导出的 CRC 变化，并新增了 116 个导出。构建没有关闭 MODVERSIONS、CFI、UBSAN 或签名保护。

[原始结构差异](../test/gki-layout.diff)包含两处使用预留空间和六处类型从声明变成完整定义。任务的信号量状态占一个保留字，共享内存创建者链表改用单指针 hlist 头，占另一个保留字。nftables 使用 ipv4 对齐前的空隙。[17 个结构的 BTF 对照](../results/106-layout.json)覆盖 1,076 个原有字段位置。QEMU 单独验证了创建者退出、主动删除、强制回收、SEM_UNDO、消息队列，共 32 轮、224 段共享内存。

这是定制的 ACK 内核。早期显示保留和部分平台适配仍在核心中，尚未取得 Google GKI 认证。4.14 的模块不能直接复用。参见 [GKI 架构](https://source.android.com/docs/core/architecture/kernel/generic-kernel-image)、[稳定 KMI](https://source.android.com/docs/core/architecture/kernel/stable-kmi)和 [ABI 监控](https://source.android.com/docs/core/architecture/kernel/abi-monitor)。

## 构建路径

在干净的固定版本 Kleaf 工作区使用[上游连接驱动归档](wlan.md)。指定 CHOPIN_GUESTS=layout 选用保留原版 cgroup 控制器集合、PTSHARE 和 GKI 模块归属的配置。较早的 CHOPIN_GUESTS=1 仅用于功能差异研究，未通过此版的 KMI 验收。需要与本机匹配的本地 ROM 构建环境。

```bash
VARIANT=chopin CHOPIN_GUESTS=layout BAKASU_SRC="$BAKASU" \
  CHOPIN_WLAN_TAR="$DONOR_TAR" KLEAF_OUT="$CACHE" \
  tools/build-gki.sh "$KERNEL" "$DIST"
python3 tools/audit.py "$DIST" "$BASE_DIST" --layout --wlan --check-hashes
tools/audit-gki.sh "$KERNEL" "$BASE_DIST" "$DIST" "$REPORT"
```

Android 端沿用[受监控的启动流程](session.md)，stage-probe.py 使用 --trial --native-bpf --graphics --no-bootanimation --awake-trial --extended-trial --vm-session，software-vendor.py 使用 --lvts --battery-thermal --late-warnings --no-lineage-charge --software-display-only --watchdogd --extended-trial --vm-session --native-udc。重新构建第一阶段 init 和只读 EROFS。extend-ramdisk.py --vm-session 以保留的第 9 版 ramdisk 为输入。USB 控制器的匹配移到 Android 配置，通用 UDC 驱动保持上游实现。

在有私有 local/phone、local/host 和 local/corner-src 的目录运行 tools/pack-host.sh，依次传入构建输出、刚生成的 ramdisk 和新输出目录。打包器验证模组架构、签名标志、版本、导入符号和依赖，再写入 Android 首阶段的 lib/modules。工具不自动刷机。[实机记录](../results/106-gki.json)中 16 个模块均已加载，zRAM 由系统启用，USB 为 configured。新版本没有测试 Wi-Fi 功能。

使用 hostctl.py 时传入对应版本私有目录 --archive，里面必须有已记录的 awake-host-a.img 和匹配备份 original-a.img。正常重启仍进入 B 槽。仅适用于这台已经安装配对镜像的设备。
