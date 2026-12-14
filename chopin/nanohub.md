# Chopin 协处理器交接和模块依赖

## 实机结果

同一台国行 8 GiB K10A，同一份 PixelOS 17，两槽 SCP 固件摘要相同。原内核向 Android 注册 28 个硬件传感器，早期 6.18 向 Android 注册 23 个。差额是 ICM40607 加速度计和陀螺仪、AKM09919 磁力计及前后 BU27030 光线传感器。test/hf-devices.c 只查询设备信息。[原机对照](../results/124-scp.json)给出了机型和单位换算系数。

| 轮次 | 结果 |
|---|---|
| [122](../results/122-fallback.json) | 改动原厂 SCP 兼容标识后未进入 Android，手机自动回到 B。重新启动的系统报告 lk_crash，没有足以定位具体崩溃点的内核堆栈。 |
| [123](../results/123-scp.json) | 保留原厂标识后启动成功。LK 会把节点状态写成四字节的 okay，缺少字符串结束符，6.18 不会据此创建平台设备。NFC 等待时间调至 230 毫秒后，这次启动读未应答降至零，一次写未应答后恢复。 |
| [124](../results/124-scp.json) | 保留原厂节点，在独立节点描述所需窗口，打包时回查原机寄存器表。运行时分别核对 5 MiB 固件窗口和 5 MiB 共享窗口，原机加载的固件大小为 0x14d800。 |
| [125](../results/125-nanohub.json) | 使用原厂冷启动路径，仅释放核心 0，固件随后启动两个核心。只看前两个邮箱时没有收到 READY，超时退出。 |
| [126](../results/126-nanohub.json) | 第 3 号邮箱位 15 返回 READY，TCM 大小 1,572,864 字节。位 12 同时有共享日志环的初始化请求。未收到传感器服务就绪消息。 |
| [127](../results/127-nanohub.json) | 清理启动通知、完成共享缓冲区应答并申请短时唤醒。第 2 号邮箱返回 NanoHub 数据。设备名匹配，收到 123 条加速度记录，间隔 9,945–9,948 微秒，无越界、时间倒退、CRC 错误或发送端忙。已发送关闭请求并释放唤醒。 |

本次直接使用引导程序交接的手机固件。共享区按本机 4.14 内核的 VOW、SENS_MEM 和日志分配表排列。FIFO 头为 16 字节，记录长 44 字节。采样程序只输出统计结果和排错所需的状态。未转储固件内容，未修改 SCP 分区。样本验证静止重力的量级，不覆盖实际旋转或其他传感器。

## GKI 接口

在 lab23 配置上增加 CHOPIN_CCF=1 和 CHOPIN_SCP=1。给 tools/audit.py 增加 --ccf --scp。保持 Android 17、KMI generation 6 和 4 KiB 页。MediaTek 通用时钟代码相互引用，作为同一个 chopin-ccf.ko 先于设备时钟加载。[这次启动](../results/127-rom.json)加载了 41 个首阶段模块。[结构位置](../results/127-layout.json)仍保持一致。

| 对照 | [125](../results/125-imports.json) | [127](../results/127-imports.json) |
|---|---:|---:|
| 相对 Google 基线新增的核心导出数 | 30 | 14 |
| 首阶段模块使用的新增核心符号数 | 24 | 8 |
| 首阶段模块中只引用稳定清单的模块数 | 22 / 40 | 23 / 41 |

时钟支持模块引用 57 个符号，SCP 模块引用 37 个，都包含在固定的 10,049 个接口中。仍有驱动依赖其他板级模块，以及图形、空闲、热保护等方面的核心扩展。全量导出仍比原版多 237 个，其中 223 个由模块提供。另有 10 个清单外的 Rust CRC 差异。这些检查不等同于 GKI 认证。

## 复核

~~~sh
cc -Wall -Werror test/nanohub-packet.c -o "$WORK/nanohub-packet"
"$WORK/nanohub-packet"
python3 tools/module-kmi.py "$REFERENCE" "$DIST" "$IMAGE/modules.json" \
  --stable-only chopin-ccf.ko --stable-only chopin-scp.ko
python3 tools/scp-trial.py "$IMAGE/boot.img" "$CONTROL"
~~~

最后一条默认只检查启动镜像、固件、保留区、温度和回退状态。仅在上述单次诊断版且现场有人看护时附加 --sample。启动未通过或硬件布局不匹配时不要继续。不要对已由 Android 接管的传感器重复执行单次冷启动。
