# MT6893 相机 DMA

## 进度

[第 164 轮](../results/164-camera.json)确认原厂相机进程申请的第一个设备地址属于 416 号端口。分配、命名和共享缓冲区已经成功。相机在缺少设备地址时停止初始化。本分支基于 [lab29 的设备适配](camera.md)，单独开发这个端口和映射生命周期。

只使用本机 64 位相机接口。设备树、驱动和测试都没有接管显示侧 M4U0，用户进程不能通过此接口选择任意端口或指定物理内存。相机服务默认关闭，内存路径需要显式激活。

| 路径 | 检查依据 | 用途 |
|---|---|---|
| MDP | 本机设备树的第二个多媒体 IOMMU，基址 0x1f027000，SPI 498 | 绑定 Google 内核的 `mtk_iommu` 模块 |
| SMI | MDP 公共总线 0x1f002000，相机侧 LARB13 0x1a001000 | 绑定 `mtk-smi`，读回路由与时钟 |
| 相机入口 | 原厂 MT6885 端口表的 LARB13 端口 0，编号为 13 × 32 | 在等待驱动接管前保留原设备树中的旧引用，并将新客户端限制到单独的端口 |
| 地址范围 | Google 驱动中对应的第 2 区及其保留区域 | 起点 8 GiB，终点在 12 GiB 前 8 MiB，排除两个各 64 MiB 的 CCU 窗口 |

Google 的 [6.18.67 MediaTek IOMMU 源码](https://android.googlesource.com/kernel/common/+/3a182c7628ca5d85d08438b5772e0033a5a6b35a/drivers/iommu/mtk_iommu.c)已含 MT6893 表项。这一配置使用共享页表，构建时通过[板级补丁](../patches/chopin-m4u.patch)接入原有的 M4U 实例列表。保留 GKI 的 DMA API、页表和中断处理。

## 实机记录

- [第 166 轮](../results/166-mdp.json)三个设备正确绑定，实测 TVDPLL 为 594 MHz。MDP 公共时钟已经开启，临时启用相机 LARB13 后读取状态。M4U1 无继承页表，退出时相机断电，时钟引用归零，显示持续工作。新增的两个驱动[全部使用稳定接口](../results/166-imports.json)。
- [第 167 轮](../results/167-mdp.json)相机端口进入 DMA 组，系统显示 CCU 区间已保留。最初的检查假定地址区长度为 4 GiB，未扣除 ACK 的 8 MiB 间隔，驱动在第 12 步拒绝接管。已将域校验及每次映射的范围检查改用同一上界。

## 复核

在已配置本机传感器、时钟及 GKI 模块的构建环境中增加 `CHOPIN_CAM_MM=1`。先运行下列离线检查。这些测试不会访问设备。

```sh
python3 test/camera-wiring.py "$STOCK_LIVE_DTB" "$MERGED_DTB" --memory
python3 test/camera-memory.py
python3 test/camera-dma.py
python3 test/camera-heap.py
python3 tools/verify-camera-modules.py "$DIST" "$IMAGE_DIR/modules.json"
```

实际检查由驱动持有相机的电源和时钟。独立测试仅分配 16 KiB 系统 DMA-BUF，检查全部设备页都映射至该缓冲区的对应页，释放后再次检查映射已撤销。此测试不发起图像传输。相机测试阶段保留缓冲区引用，防止厂商库通过不同文件描述符重复导入时提前撤销映射。停止服务并关闭接口后释放所有引用。日志只保留计数和寄存器状态。
