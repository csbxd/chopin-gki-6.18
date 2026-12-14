# 来宾 CPU 配额与分层文件系统

## 选择 DroidSpaces 的 CPU 配额

在装有本项目配对镜像的手机上，按[启动说明](reentry.md)进入 A。容器停止时可以指定 `tools/hostctl.py start-lab --ds-cpus 4`。从 B 进入时也可以将参数加到 `enter --with-lab` 后。DroidSpaces 会保存这个值，省略参数沿用已有配置。这台机器原来为 1，恢复时在容器停止后指定 `--ds-cpus 1`。参数不改变 Alpine-KVM 的 vCPU 数量。

在两个来宾都运行时，`python3 tools/guest-cpu.py 4` 检查预期的四核配额。测试为每个允许的 CPU 分配一个线程，逐次检查所在 CPU 和百万字节的 SHA-256 摘要。Android 端从两个 crosvm vCPU 的 schedstat 和容器 ds-enter 的 cpu.stat 读取时间增量。表格最后一列只计两个 vCPU 各占采样间隔超过 20%、容器合计超过 50% 的区间。

| 配额 | 容器 CPU 时间除以墙钟时间 | 校验数据块数 | 同期忙碌区间总时长 |
|---|---:|---:|---:|
| 1 | 0.989 | 1770 | 2.28 秒 |
| 2 | 1.976 | 3632 | 2.33 秒 |
| 4 | 3.779 | 6864 | 2.08 秒 |
| 8 | 5.922 | 8963 | 2.08 秒 |

[第 98 轮记录](../results/98-cpu.json)中，双 vCPU 虚拟机在各采样点保持同一进程。短时负载用来确认并行执行，配额代表上限，吞吐量随调度和其他负载变化。完成后核对了原容器配置的全部字节。

## OverlayFS 和 fuse-overlayfs

启动[来宾网络](uplink.md)后运行 `python3 tools/guest-storage.py`。每个来宾在自己的挂载命名空间中用 apk 下载、验签并临时解包 fuse-overlayfs 和 fuse3-libs。测试使用 `/var/tmp` 下的独立目录。容器的 `/tmp` 是 tmpfs，首次用它做原生 OverlayFS 的上层时，新建文件遇到 SELinux 文件系统关联拒绝。改用容器磁盘上的 `/var/tmp` 后通过，保持 Enforcing。

[实测结果](../results/98-storage.json)覆盖 1 MiB 文件局部改写、fsync、删除下层文件在合并视图中的可见项、重命名、软链接及重挂。卸载后对比原始下层和写入后的上层，再移除临时目录。DroidSpaces 运行的是宿主 6.18 内核，DroidVM 使用来宾自己的 Alpine 7.3 内核。尚未据此验证完整的 Docker 工作流。

## USB 中断记录

两次 ADB 短暂中断时电脑内核都记录到 xHCI 总线注销并重新注册，尚未确定触发原因。第一次中断留下手机端临时程序，已校验并移除。联网工具现在会在路由就绪时删除该程序及临时目录。已验证删除后运行中的转发仍有效，手动停止正常。恢复时一次 HTTPS 握手中途关闭，随后三端重新下载并通过校验。仍需手动重建掉线的连接，未验证初始化过程中断线的清理。

## Android 宿主通过 USB 上网

在 A 槽启动且不运行来宾时，电脑端执行 `tools/usb-network.sh android start`。这条模式使用临时 TAP `eth98` 和 Android EthernetTracker。系统 DHCP 获取 `10.231.97.2/30`，默认网关为 `10.231.97.1`，不会修改 Android 默认路由。用 `tools/usb-network.sh android test` 可以从手机系统 curl 下载公开 HTTPS 文件。

真机测试中，Android ConnectivityManager 的默认网络为 Ethernet，应用层 HTTPS 返回 200，TLS 校验通过，下载 488190 字节。测试应用只用于确认普通 UID 的网络能力，测试结束后已卸载。`results/99-android-ethernet.json` 保存结果。来宾 USB 转发仍使用另一条 `guest` 模式和 `tun-chopin`，两者不能同时启动。
