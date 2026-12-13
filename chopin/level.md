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
