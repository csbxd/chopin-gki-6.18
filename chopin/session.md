# 常醒虚拟化宿主模式

本模式用于已验证的 8 GiB chopin，运行 Android 17、自编译 6.18.67 和 BakaSU。A 槽只进入这一次宿主会话。普通重启进入已验证的 B 槽 PixelOS 4.14。回到 B 槽不会自动擦除 A 槽，也不会自动启动两个来宾。先让来宾正常关机再重启。重新进入 A 槽仍需按匹配镜像的一次启动流程操作。

## 生命周期

1. 继续使用已知 B 槽和 A 槽最后一次尝试的启动流程。在 first stage 检查机型、启动槽、KVM、会话节点及 DT 标记，维持临时 misc 只读检查。使用旧的六分钟配置时，此功能默认关闭。
2. 进入宿主时，Android 的 watchdogd 仍以 5 秒间隔、25 秒余量管理硬件看门狗。宿主专用 rc 不含原试验的 420 秒退出指令。启动初期仍有 480 秒临时唤醒锁。内核在启动后 150 秒内没有收到激活命令就请求回退。启动超时路径和达到真实过热线时的物理重启没有刻意触发。
3. 电脑在 ADB 上线后验证两个完整 boot 的散列和 BootControl 记录，通过 HAL 指定下次进入 B。确认系统完成启动、root、SELinux、实际 watchdogd 文件描述符、两次显示和温度采样都正常后，发出一次激活命令。激活只接受拥有 CAP_SYS_BOOT 的调用者，不允许传入自定义超时、温度或内存地址。内核不依赖电脑续期。
4. 激活后，内核唤醒源 chopin-vm-host 保持 CPU 可用，显示仍可熄灭。此模式用于运行中的虚拟机，待机耗电可能较高。没有将第 95 轮计入 s2idle 或深度休眠测试。
5. 每秒读取 17 个 LVTS 温区及电量计缓存。第 148 轮起，开发版不再因单次 84 °C 读数重启。温度等级和临界点见[调频记录](cpufreq.md)。确认拔线放电时电池达到 50 °C、接入供电或供电不确定时达到 45 °C、电量不高于 10% 都会请求回退。电量计与 USB 检测分别按自身的 3 秒和 2 秒周期更新。第一个有效样本后，必要读数失效也会请求回退。电量计和 USB 为只读，完整充电管理仍待移植。

## 构建与复核

在 lab14 圆角缓冲区配置上，给 stage-probe.py、software-vendor.py、extend-ramdisk.py、pack-probe.py 四个步骤都增加 `--vm-session`。保留 `--extended-trial` 以及原有 ROM 监控与硬件看门狗选项。打包器拒绝不匹配的组合。需要匹配的本地文件、验证密钥与整分区备份。镜像、设备日志和测试盘不分发。

`tools/enter-host.sh CAPTURE BOOT CONTROL` 在发出单次 A 槽重启请求后运行，不负责安装镜像。ANDROID_SERIAL 必须明确选择目标设备。BOOT 是已签名 A 槽宿主镜像，CONTROL 是已核对的 B 槽完整备份。该脚本会通过 BootControl 设置下一次启动目标。仅检查激活条件可在 B 回退已经选定后使用 `tools/activate-host.py BOOT CONTROL`。第 95 轮使用的是同一激活器和本机启动包装脚本。归档后的通用包装脚本已通过语法检查，未再重启手机复测该包装脚本。

- `python3 test/session-guard.py` 用编译后的采样函数及模拟输入测试各温区、断电、电池和传感器不可用时的边界。
- `tools/session-sample.py FILE --until 655` 检查当前应用的实际可执行文件、原 qcow2 的打开状态、KVM fd、两个 vCPU、容器与 Android 服务身份、显示链路和内核监控。原始 PID 与路径只留在本地。
- `tools/session-memory.py CAPTURE --console CONSOLE --container CONTAINER` 固定两个来宾各 32 MiB 随机数据，比较跨过旧版期限后的 PID 和 SHA-256。第 95 轮两个摘要均匹配。虚拟机临时目录首次清理失败，已单独核对并删除，改用子 shell 后两端都重新通过创建、校验和清理测试。
- `tools/level-proof.py CONTROL_LOG CAPTURE --awake-host` 对比相同程序的两批 IRQFD 样本，不要求主动挂起。最后用 `tools/session-proof.py CAPTURE BOOT IMAGE LEVELS CONTROL` 汇总，其中 IMAGE 为未压缩的内核，LEVELS 为该轮逐核报告。文件校验助手已同时识别带编号的 6.18 vCPU 与旧版未编号句柄。
