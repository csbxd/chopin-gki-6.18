# 虚拟 GICv3 电平中断回执

本测试仅使用 KVM 为内存来宾创建的虚拟 SPI。SPI32 与 SPI33 指虚拟 GIC 的共享中断编号，与面板的 SPI 总线、触控引脚和真实外设中断无关。

## 两条路径

在一个全新的 VM 上，先让来宾把虚拟 SPI32 配成边沿触发，验证 eventfd 注入、读取 pending、清除 pending 和解绑。保留 SPI33 的电平触发模式。来宾打开 Group 1，CPU 接口启用合并优先级下降与停用的 EOI 模式。两组试验均要求来宾从 IAR 读到 33，宿主从重采样 eventfd 只收到一次计数 1，然后来宾再读 IAR 得到 1023。重复两轮后解绑 IRQFD，重新写入 eventfd，检查没有产生新中断且计数仍由用户态读回。

- direct 在读取 IAR 和写入 EOIR 之间不主动退出到用户态。
- split 在两条指令之间增加一次 MMIO 退出。宿主检查 EOI 前没有回执，然后重新进入来宾执行 EOIR。等待回执最长 500 毫秒。超时单列，不能记为成功。

这比仅检查 KVM_CAP_IRQFD_RESAMPLE 多验证了活动中断在退出与重入期间的状态，以及重新注入和解绑行为。测试不包含设备直通。

## 复核

1. 在构建诊断 initramfs 的既有参数上加 `KVM_LEVEL_TEST=1`，或在编译 `test/kvm-io.c` 时加 `-DKVM_IO_LEVEL`。该模式使用 split。对 QEMU 设置 `INITRD` 和 `KVM_LEVEL_TEST=1`，检查 `tools/proof.py --expect io_pass irqfd_level_resample`。板级测试第 81 轮使用提交 `43519aa` 的不绑核版本。两次回执、解绑、vhost-net、vhost-vsock、PMUv3、Alpine、DroidSpaces 和跨待机 vCPU 检查均有[实机证据](../results/81-scan.json)。
2. 设置 `ANDROID_SERIAL`、交叉编译器 `CC`。在控制系统运行 `tools/level-trial.sh CONTROL control`。在已核实回退槽的 Android 试验中，分别在首次挂起前和第三次恢复后运行 `tools/level-trial.sh TRIAL before`、`tools/level-trial.sh TRIAL after`。每次新建两个静态程序，分别在 8 个 CPU 上执行，记录实际运行 CPU、poll 返回值及临时文件散列，退出时删除测试文件。
3. 用 `python3 tools/level-proof.py CONTROL TRIAL` 验证。不同轮次所用测试程序的 SHA-256 必须一致。4.14 缺少两个 vhost 节点，即使 direct 的中断检查通过，整套 IO 程序仍返回 2。6.18 要求整套返回 0。QEMU 只验证内核回归，硬件 KVM 另在红米上验证。

## 真机结果

同一台设备使用两份按路径区分的 AArch64 静态程序。在控制系统和 6.18 中逐一比对过程序散列。下表只统计 SPI33 收到回执且解绑检查通过的 CPU 数量。

| 运行环境 | direct | split |
|---|---:|---:|
| 控制系统 4.14.357 | 8/8 | 0/8 |
| [第 82 轮](../results/82-level.json) 6.18，第一次挂起前 | 8/8 | 8/8 |
| 第 82 轮，三次唤醒后 | 8/8 | 8/8 |
| [第 83 轮](../results/83-level.json) 6.18，第一次挂起前 | 8/8 | 8/8 |
| 第 83 轮，三次唤醒后 | 8/8 | 8/8 |

4.14 在 split 的首轮得到中断号 33，EOI 后 poll 的返回值为 0。6.18 的同一检查均得到 1。在固定的 6.18 源码 `arch/arm64/kvm/vgic/vgic-v3.c` 中，软件重采样的电平中断活动期间不会再写入 pending 位。控制系统源树中对应路径没有该条件。这与上述差异相符，未单独做内核补丁回退归因。

第 83 轮还在 DroidVM 和 DroidSpaces 首次待机恢复后，在第二个独立 VM 上运行八个 vCPU 的 Linux 客机。工具 `tools/parallel-kvm.sh TRIAL GUEST` 复用已核对摘要的本地来宾目录，检查执行前后两个原进程的 PID、启动时间和 crosvm 的 KVM 文件描述符。八个客机 CPU 全部完成定时器检查，跨核父子进程得到 42，最后用 PSCI 关机。[记录](../results/83-android-wrr.json)里的时间窗口是两次宿主观察之间的间隔。该额外客机没有参与后续挂起。既有应用客机和容器持续到第三轮挂起之后。

[第 84 轮](../results/84-level.json) 的 split 仍然在待机前后各通过 8/8。第一次 direct 批次通过 6/8，另有两个前置步骤没完成。请求 CPU3 的进程在能力枚举时退出 137，请求 CPU4 的进程在第二次读取共享字时未得到 65。两者都没有进入 SPI33 测试，不能算成中断通过，也不能直接归因为漏中断。在首次待机之后单独使用同一程序交替指定 CPU3、CPU4，各自 3 次均通过。第三次唤醒后 direct 通过 8/8。严格模式拒绝这批不完整的结果，`--report-incomplete` 才会生成带失败类别和独立复测计数的报告。

## 读回对照

第 87 轮的首批 direct 测试在请求 CPU7 的那次运行中，来宾已通过 MMIO 报告写入 65，宿主随后按地址读取时检查失败。第一次唤醒后，在同一宿主上交替运行两版程序。两版均使用 `-DKVM_IO_LEVEL -DKVM_LEVEL_AFFINITY -DKVM_IO_DIRECT_EOI`。基线使用 d305128 的 `test/kvm-io.c`，另一版增加 `-DKVM_IO_READBACK_SYNC`，在 KVM_RUN 返回后、宿主读取同一私有页之前，再对该缓存行做一次清理和失效。两版都保留原有的写入前同步、脏页位图和 SPI 检查。

`tools/level-repeat.sh TRIAL ORIGINAL SYNC_READ` 每组依次运行基线、增加同步、增加同步、基线，共六组。只在第一个来宾网络检查完成、下次挂起之前运行。基线通过 11/12，另一次仍在读取 65 时失败。增加同步后通过 12/12。采样不足以证明问题完全消失。这里用的裸机来宾关闭了一级地址转换和缓存，不能用这一结果判断普通 Linux 来宾的数据一致性。

第三次待机恢复后，使用原程序进行的 split 批次在请求 CPU6 时也出现一次相同的前置读回失败。设置 `KVM_IO_READBACK_SYNC=1`，在独立目录重跑 `tools/level-trial.sh` 的 after 阶段。增加同步后两条路径均在八个 CPU 上通过。保留[首批结果和单独复测](../results/87-level.json)，其中 all_trials_passed 仍为 false。
