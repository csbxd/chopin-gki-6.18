# 在已安装的两个系统间切换

第 96 轮使用 lab15 的一对已验证启动镜像。A 槽是 Android 17 / 6.18.67 KVM 宿主，B 槽是原 PixelOS / 4.14.357。两个系统都能读取这台手机上的原 Alpine-KVM 磁盘和 alpine-ds 容器。切换时先正常停止来宾，不迁移内存中的运行状态。普通重启仍以 B 为目标。

## 本机用法

在有本地备份的工作目录里运行，设置 ANDROID_SERIAL 明确选择 USB 连接的 chopin。需要 root ADB、Python 3、lab15 的 `local/verified-lab15` 和已核对的 `local/phone/SHA256SUMS`。源码仓库没有包含镜像和设备标识。工具不安装 ROM，不改分区大小，不适用于其他机型或其他 boot 组合。

| 命令 | 作用 |
|---|---|
| `tools/hostctl.py check` | 仅读取当前启动环境、引导分区散列、更新状态和 BootControl。 |
| `tools/hostctl.py verify` | 检查两个正在运行的来宾，核对原有文件并计算 6 × 7。 |
| `tools/hostctl.py stop-lab` | 让 Alpine-KVM 同步、关机，停止 alpine-ds，核实两个环境都已退出。 |
| `tools/hostctl.py return-b` | 在 A 槽上检查来宾已停止，确认下次目标为 B，正常重启手机。 |
| `tools/hostctl.py enter --with-lab` | 从 B 槽申请一次 A 槽启动，保持 USB 连接直至显示 HOST_ACTIVE_NEXT_B，并启动两个来宾。省略 `--with-lab` 只进入宿主。 |
| `tools/hostctl.py start-lab` | 在当前系统启动已配置的来宾。对已运行的来宾只做验证及 A 槽来宾设备准备。 |

`enter` 在 B 上要求没有活动的虚拟机及容器。可指定新的 `--capture DIR`，默认在归档同级生成私有记录目录。激活前须持续连接电脑。不要在 OTA 或快照合并期间切换。当前系统的电池门槛、硬件看门狗和启动期限见[宿主模式](session.md)。

## 具体写入与回退

`enter` 不重写 boot、vendor_boot、dtbo 或 vbmeta 镜像。它核对这些分区和 vbmeta_system、vbmeta_vendor 双槽共 12 个摘要，调用本机的 BootControl HAL 选择 A，再读回校验 misc 的 32 字节 BCAB 记录。仅在已验证的布局下把 A 的剩余尝试次数改成 1、清除 A 的成功标志并更新 CRC，保留 B 的可启动状态。操作后要求 HAL 和原始记录一致。A 启动后运行 `tools/enter-host.sh`，由标准 HAL 选回 B，经监控和显示检查后激活。Windows、其他版本的 BootControl、非 root shell 及已有更新任务的设备未经验证。切换有风险，修改镜像或 ROM 后须重新审核，不能沿用此布局的假设。

## 实测与限制

- [第 96 轮往返](../results/96-reentry.json)从 A 正常关机回到 B，再通过一次命令回到 A。两个来宾各自生成独立的 1 MiB 随机文件，三次打开时 SHA-256 一致，最后已移除。控制系统首次拉起虚拟机失败，等待桥接和 DHCP 连续两次就绪后成功。启动脚本已加入这项等待。
- 从 B 进入 A 时使用了明确指定的日志目录，自动启动了两个原有来宾。之后增加了来宾设备准备步骤，并在同一次 A 会话中单独冷启动来宾验证。未重复测试新版默认日志目录的完整手机重启。
- [真实来宾探测](../results/96-runtime.json)验证了两个环境的 4 MiB 文件同步、重命名、内存映射、文件描述符传递、epoll、eventfd、timerfd、伪终端、进程退出码、IPv6 回环收发以及临时 TUN 创建和删除。只测试了 FUSE 节点打开，不代表完整 FUSE 文件系统挂载。虚拟机的 cgroup2 临时子组设为 64 MiB、8 个 PID，读回配置并检查子进程加入，未故意耗尽资源。
- A 上的 `start-lab` 在虚拟机内加载现有 fuse 和 tun 模块，必要时挂载 cgroup2。在独立容器网络命名空间内仅启用 lo 的 IPv6 回环。未更改容器外部网卡的 IPv6 设置。来宾再次关闭后需要通过相同工具启动以复用这些设置。
- 网络校验只用两条本地来宾网桥。容器无 WAN。DroidVM 的 USB 枚举及自动挂接规则预演返回空列表，未连接可测试的直通设备。无线、相机、充电控制和待机方面仍有 lab15 所列限制。
- 首次运行扩展脚本时超出了 Alpine 控制台命令行长度，已中止残留的续行。现在将压缩后的探针分段发送到私有临时目录，解压后先核对 SHA-256，再执行和清理。命令助手拒绝超过 1800 字节或含换行的输入。
