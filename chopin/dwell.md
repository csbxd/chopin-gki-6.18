# 六分钟待机与显示对照

## 复现范围

在 lab9 的私有、已验签镜像基础上测试。只支持本仓库验证的 8 GiB CSOT 机型、A 槽限时运行及 B 槽回退。保持原有电池和片上温度监测、USB 外设模式、串行号限定的 ADB 会话与已验证的 BootControl 流程。不要将这个配置用于无人值守或长期休眠。

1. 按 lab9 的 Android 构建选项，给 `tools/stage-probe.py` 和 `tools/software-vendor.py` 都增加 `--extended-trial`。使用 Android 的 host_init_verifier 和 fsck.erofs 验证生成文件。将本机私有文件传给 `python3 tools/extend-ramdisk.py ORIGINAL.gz INIT GRAPHICS.erofs OUTPUT.gz`。工具只替换已知原版启动包中的两个普通文件，保留固件和其他条目。再按现有流程打包并验签。
2. 执行 `tools/check-trial-temperature.sh` 做启动前检查。确认控制槽已选择，运行 `tools/thermal-guard.sh --extended-trial` 时必须让它独立于 USB 会话，在手机上运行并收集日志。保留主机端并行监控。上限为主动重启约 360 秒、手机端后备 390 秒、watchdogd 服务 420 秒、唤醒锁 480 秒。硬件看门狗的喂狗间隔与超时参数没有改变。主机可用 `tools/observe-window.py 360` 跨 USB 重新枚举等待有效的 uptime 读数。
3. 使用 `tools/scan-series.sh` 从 ADB 上线连续测到开机约第 83 秒。第 85 秒后再启动隔离的应用环境。初次挂起使用[原有流程](suspend.md)，对照两个进程的 PID 和启动时钟字段、文件与计算值。确认网络校验通过后，在关闭客机之前运行 `tools/lab-dwell.py CAPTURE RUNTIME --exe CHECK --console VM_HELPER --container DS_HELPER`。CHECK 由 `test/alarm-freeze.c` 编译。脚本在开机约第 185 和 280 秒检查温度、看门狗、回退与运行环境，再分别准备内存、请求待机、检查内存、双向验证网络。若另一个 RTC 闹钟先触发，继续收集数据并保留提前唤醒标记，不修改系统闹钟。
4. 两端独立的临时进程把随机块保留在内存中。每轮新建一块，摘要只在本地与该轮先前记录配对。不把两轮合并视为一块跨全程保存的内存。工作进程最多等 45 秒，脚本结束后清理本次生成的临时目录。
5. 关闭两端工作负载，完成最后的 PMU、温度和扫描检查。正常重启并恢复启动分区。用 `tools/display-proof.py`、`tools/android-proof.py` 和 `tools/dwell-proof.py CAPTURE BOOT IMAGE PREVIOUS_PSTORE --require-continuity` 生成脱敏结果。严格模式要求同一组进程连续跨过三次挂起，验证额外两轮保存在本地的前后摘要，并检查三次 PMIC 唤醒和各核计数。原始控制台和进程日志不分发。

## 实机记录

- [71](../results/71-android-flow.json) 完成 365.23 秒和三次挂起。最初的内存测试命令退出了客机控制台，两个环境随后关闭并重新启动。[第一次](../results/71-first-network.json)和[第二次](../results/71-second-network.json)运行的网络测试都通过。[连续性报告](../results/71-dwell.json)明确记录两次启动，只有后两轮共用同一组进程。此次手动重试改在约 239、280 秒执行，当时只存储了比较结果和初始摘要。
- [72](../results/72-scan.json) 在独立诊断 ramdisk 上使用 `SLEEP_TRIAL=usb-freeze SCAN_DWELL=1`，先空闲 40 秒，再重复写入 120 帧相同像素，并通过 FBIOBLANK 测试消隐及恢复。未观察到 OVL 欠载。
- [73](../results/73-scan.json) 增加 `SCAN_COPY_LOAD=1`，分别用 1、2、4、8 个核心在私有内存执行短时复制。数据比对均通过，最高片上温度 66.139 °C。已取得的硬件采样正常，部分连续的内核消息受速率限制，不能据此排除其他负载的带宽问题。
- [74](../results/74-android-flow.json) 左右扫描均正常。[首次联合运行](../results/74-network.json)完成应用暂停、宿主待机和网络测试。第二次挂起 2761 毫秒后提前唤醒，当时检查器退出，未能复核内存。第三次只测试空载 Android。
- [75](../results/75-android-flow.json) 首次启用 84 °C 片上、43 °C 电池停测线。启动约第 42 秒出现显示异常。挂起恢复后主机脚本遇到空的 USB 读数，提前结束等待，约 118 秒主动重启。网络传输被打断，未计为通过。后续监控改用一次采样检查槽位、内核、watchdogd、开机状态、运行时间与唤醒锁。
- [76](../results/76-android-flow.json) 主机在 USB 重连后继续观察，运行到 365.29 秒。挂起前后控制器和触控仍可查询，触控保持 A3。[连续性](../results/76-dwell.json)及[网络](../results/76-network.json)均通过，显示欠载再次出现。

## 读数解释

RDMA 的中断状态位 3 和 4 分别对应异常帧结束和 FIFO 欠载。OVL 中断状态位 2 对应帧欠载。诊断只读取锁存位，不应答或清除。结合每次窗口内输入和输出行变化、最小行、最大行、越界量以及 DSI 视频状态判断。只有在实际覆盖大部分屏高且无欠载时才把该窗口视为完整扫描。早期错误位可能一直保持，因此不能把多个有错误位的采样计为多次独立故障。没有用屏幕截图或接触坐标作证据。
