# chopin 短时待机和唤醒

本配置只用于 8 GiB MT6891Z/CZA 的短时、有人看护的 A 槽测试。保留 B 槽、限时唤醒锁、系统看门狗和温度监测。跨待机的硬件看门狗仍计时，**不适合长期休眠**。所有待机测试明确请求 `freeze`，没有切断 CPU、集群或整个 SoC 的电源。系统时间暂停长度不能说明电池续航收益。

## 实机对照

| 轮次 | 观测 |
|---|---|
| [55](../results/55-suspend.json) | MT6359 实时时钟中断和设备挂起回调通过，通用年份映射读成了 2086 年。设备测试的五秒是内核调试等待，没有进入待机。 |
| [56](../results/56-suspend.json) | 按原厂格式将七位年份从 1968 年算起，RTC 时间落入电脑记录的试验区间。PMIC 闹钟四秒后触发，系统挂起成功计数增加。同一 KVM vCPU 保留了内存、寄存器和执行位置，但 cpuidle 关闭时两种计时均为 3999 毫秒。 |
| [57](../results/57-suspend.json) | 打开 WFI 和本地时钟暂停。八核均进入一次 s2idle，总用时 4007 毫秒，CLOCK_MONOTONIC 只走了 26 毫秒。USB 设备在这轮待机之后才连接。 |
| [58](../results/58-thermal-stop.json) | Android 完成启动，应用虚拟机与容器分别通过文件校验、计算与暂停恢复检查。片上温度达到 72.011 °C 后按预设阈值重启。并发网络没有完成，未执行待机。 |
| [59](../results/59-android-usb-busy.json) | 暂停应用负载，单独测试 Android。USB 已连接时，MTU3 等待 IP_SLEEP_STS 超时并返回 EBUSY，ADB 重新连接。系统挂起计数未变。 |
| [60](../results/60-suspend.json) | 保持 USB 控制器的时钟与 PHY 供电，仍执行外设断开、端口暂停、中断同步与恢复。CDC ACM 在待机前后均进入 configured 状态。总用时 3999 毫秒，系统计时暂停 3978 毫秒，八核均进入待机。KVM vCPU 在恢复后返回 84。 |

## 实现和验证

- 在 lab7 的打包配置基础上加 `--rtc --idle-wfi`。RTC 通过主线 MT6359 MFD 提供的 MT6358 兼容资源绑定，寄存器起点 0x0588，对应原厂基址 0x0580 加 8。保持硬件时钟只读，允许一次性闹钟并保留其他中断使能位。若已有闹钟，独立诊断不会覆盖它。
- WFI 驱动只在此设备树启用，保留 EL2 和 CPU 上下文。普通空闲使用本地计时器或广播计时器，待机由 cpuidle 核心暂停、恢复 tick。未启用需要原厂电源管理固件配合的 CPUOFF 和集群掉电状态。
- USB 供电保持策略仅适用于明确标注的 chopin 外设模式和 s2idle。正常运行时电源管理、主机模式与深层挂起沿用原流程。USB 连接会重新枚举，不能假定现有 ADB 会话不断线。
- 使用 `SLEEP_TRIAL=usb-freeze` 生成独立诊断 ramdisk，再按 [触控文档](touch.md) 添加机主自备的已校验触控固件。先验证两秒 RTC 闹钟，随后创建一个真正的 ARM64 KVM 客机，在首次 MMIO 退出后保留同一个虚拟机及 vCPU，定时挂起宿主四秒。恢复时，客机用先前的寄存器值和内存值算出 84。之后再测八核 Linux 客机、容器、存储和 root。QEMU 没有该机型的设备树，验证的是相同 vCPU 的两次执行，未模拟实体待机。
- 用 `tools/proof.py` 的 `--previous` 排除陈旧 pstore，再用 `--rtc-window BEGIN END` 指定电脑记录的启动前后 Unix 秒，时间窗最长 180 秒。对本轮要求 `--expect rtc_time_in_window rtc_pm_cycle s2idle_rtc idle_all_cpus held_vcpu_across_freeze usb_suspend_restore post_pm_kvm`。第 56 轮只证明 PM 流程返回，后两项计时的差值为零。
- Android 使用独立的 `test/alarm-freeze.c`，以 CLOCK_BOOTTIME_ALARM 定时触发，保留 Android 自己的闹钟队列。主机在确认 B 槽回退、开机完成、SELinux Enforcing、应用负载停止、看门狗运行和温度余量后执行 `tools/sleep-trial.sh`。手机端临时运行 `tools/thermal-guard.sh`，每秒检查全部 17 个温区及电池，75 °C 片上温度、42 °C 电池温度或运行到 132 秒时要求重启。脚本随本次启动结束，不注册开机服务。

第 60 轮之后的限时复测调整了测试脚本的门槛。电池在 39 °C 及以下即可开始下一轮，挂起操作要求全部 17 个温区低于 70 °C、电池低于 40 °C。手机和主机都在任一片上温区达到 75 °C 或电池达到 42 °C 时停止试验。内核温控和 ROM 的温度等级不变。这些是短时测量条件，不是持续负载的许可温度。
