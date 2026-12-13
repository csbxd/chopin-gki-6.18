# MT6885 显示链路采样

在 [限时 Android 配置](dwell.md) 上启用 `--light-check --light-control --display-bus observe --links`。使用已经核对过的 8 GiB K10A 设备树和带 480 秒唤醒锁的 init。两分钟对照只启用 132 秒的手机端监测上限，主机在 120 秒结束采样并请求回退。长轮次有单独的三次定时待机与来宾验证。

数据来自 MT6885 的六组 MMSYS DL_VALID 和 DL_READY 状态寄存器。信号位置按小米 `mtk_drm_ddp.c` 的 `ddp_signal_*_mt6885` 对照。每个窗口采样 100 次，三元组是 valid、ready 及同时读到两者的次数。寄存器读取有时间差，这些数值不能直接解释为硬件传输次数、带宽或帧率。各阶段只对齐与扫描行号属于同一轮采样的窗口，不采像素或面板命令内容。

[第 88 轮](../results/88-android-links.json) 中 26 个正常窗口的 DSC 状态均为 0x1，19 个停滞窗口均为 0x9，新增帧结束异常。其余窗口没有同时满足正常或停滞的筛选条件。按各列中位数比较，AAL 输出端仍然有数据，DITHER 输出端则缺少数据，DSC 输入端绝大部分采样仍然可以接收数据。双路由各自的 PQ 输出进入 DSC，MERGE0 在采样期间没有活动。下一轮额外观察两个 GAMMA 输出和两个 POSTMASK 输出。

原厂 `panel-k10a-42-02-0b-dsc-vdo.c` 为左右两边分别提供圆角图案，顶部和底部各覆盖 139 行。原厂 `mtk_disp_postmask.c` 在没有合适的图案缓冲区时使用 RELAY_MODE。项目的 simpledrm 路径没有建立这样的缓冲区。独立实验选项 `--mask-relay` 在两路尺寸、图层、使能位和压缩器状态都符合要求时只设置 POSTMASK_CFG 的第 0 位。既不读图案内容也不改 DMA 指针，任何一路回读不符时尝试还原。旁路模式不负责绘制硬件圆角。

[第 89 轮](../results/89-android-mask.json) 仍使用原来的圆角地址，增加 GAMMA 和 POSTMASK 输出计数。两路使用 DRAM 图案，配置均为 0x146，长度 2099 和 3388 字节。图案地址不在 LK 已知的帧缓冲区预留范围内。47 个窗口都观测到扫描，其中后 25 个带 DSC 和 DSI 历史错误，圆角模块的状态也从 0x7 变为 0x407。即使有过异常，也可能自行恢复。没有读取旧图案内存，不能据此证明某个进程覆盖了它。

[第 90 轮](../results/90-android-mask.json) 用同一份内核和 Android ramdisk 增加 `--mask-relay`。56 组读数都显示 0x146 变为 0x147，启动 46 组和后期 8 组均覆盖全屏。首个窗口已有 DSC、DSI 和圆角异常标志，不能将这一轮描述为无故障启动。[三轮待机](../results/90-dwell.json)的第二次提前唤醒，内存和网络校验通过。

## 由 Linux 持有图案

给 `tools/pack-probe.py` 传入 `--corner-patterns DIR`，其中 DIR 是匹配的 Xiaomi MT6893 内核源码中的 `drivers/gpu/drm/mediatek/mtk_corner_pattern` 目录。保留 `--light-control --display-bus observe --links`，不同时选择 `--mask-relay`、`--video-once` 或 `--rdma-qos`。打包器验证左右头文件和各自数组的 SHA-256，核对 DT 的两个 POSTMASK 所属 LARB 及 0 号端口，将图案写入本地测试 boot 的设备树并从合并结果回读校验。图案和打包产物不分发。

内核再次核对图案摘要、尺寸、显示链路和地址翻译状态，申请两个相邻的 4 KiB DMA 一致性页面。在两路都处于画面中段时，仅替换圆角模块的两个图案地址。切换后持续保留两页，避免硬件访问已释放的地址。不向用户态提供设置 DMA 地址的接口。扫描记录只输出指针能否正确回读，不包含地址或图案内容。
