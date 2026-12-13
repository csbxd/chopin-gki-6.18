# 双路显示的内存读取对照

仅针对已核对的 8 GiB chopin、CSOT K10A 和 LK 双路 540 × 2400 视频输出。复用 [lab10 的限时配置](dwell.md)。Android 轮次启用 `--late-warnings`，保留相机服务默认启动方式，不使用 `--rdma-qos`。没有替换 LK、DTBO 或 vendor 分区。测试用 boot 仅临时写入 A 槽。

## 路由与选择

原厂 `mt6893.dts` 的两个 2L 图层分别接入 LARB1、LARB0。对应的非压缩像素都是 6 号端口，另有 3 号 HDR 端口。打包时核对两棵设备树中的寄存器范围、LARB 引用和 IOMMU 端口号。没有修改地址转换、偏压、电源域或时钟。

- `tools/pack-probe.py --display-bus observe` 在只读模式下测量仲裁权重、请求上限、图层 ready/valid、SMI 活动、RDMA 扫描行和 DSI 错误位。 [第 81 轮](../results/81-scan.json)测得端口权重均为 0，请求上限寄存器为 0x3f3f，EMI 掩码为 0xc0000。没有把寄存器整值当作单个请求数。
- `--display-bus larb` 只在初次移交且两路寄存器、几何、扫描范围都符合预期时，将两个 0x118 处的端口权重改为原厂 `drivers/misc/mediatek/smi/mt6885/smi_conf.h` 中的 7。若回读异常则尝试回滚。不改 OSTD、其他端口或 RDMA 路由。读取诊断节点不会触发写入。
- 只对时间差小于 50 毫秒的成对开机样本比较上下游。分时点中 `bus_and_pipe_same_sample=false` 的项只可独立分析。读数分为是否扫完整屏和是否存在锁存错误两项。每次只采一段时间，未证明用户能够看到面板、显示色彩正确或完整期间完全没有丢帧。

## 结果

| 轮次 | 权重 | 启动扫描无异常 | 后续双路扫描覆盖全屏 | 定时唤醒 |
|---|---:|---:|---:|---:|
| [82](../results/82-android-larb.json) | 0 | 6/30 | 0/5 | [3/3](../results/82-dwell.json) |
| [83](../results/83-android-wrr.json) | 7 | 31/31 | 8/8 | [3/3](../results/83-dwell.json) |

第 82 轮在第 39.06 秒首次观察到异常，两路最大行号为 2 和 3，图层 valid 各为 97/100，ready 都为 0。DSI 同时出现 buffer underrun 和 input unfinished。第 83 轮在早期写入时的内核日志已经滚动，后续 41 组端口采样均读回 7，其中一次与扫描计数来自相邻采样。此前第 74 轮在未调整权重时也曾正常启动。现有数据只能说明这次对照的结果，不能证明欠载已根治。
