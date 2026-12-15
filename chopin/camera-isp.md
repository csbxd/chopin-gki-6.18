# Chopin 的 ISP6s 和相机控制器

本页记录 Android 17、6.18.67、4 KiB 页的实验分支。相机驱动与板级设备树需要配套。以下阶段都保留引导程序的双路显示，普通开机不会自行启动传感器。

## 从配置失败到原厂服务启动 CCU

| 实机轮次 | 观察结果 |
|---|---|
| [175](../results/175-camera.json) | 原厂服务会在查询时钟之前映射 14 个窗口。仅支持时钟查询时，它重复打开 ISP 2,002 次。 |
| [176](../results/176-irq.json) 和 [177](../results/177-irq.json) | CAMSV 的模块寄存器包含非 DMA 位。用第 4 位判断 IMGO，并分别检查传感器、取景和时序状态后，三个 RAW 与八个 CAMSV 都空闲。 |
| [178](../results/178-irq.json) | 11 路分别完成复位。SW_CTL 从 2 到 3，经 6 回到 2，就绪位可以保留。原厂服务成功映射 14 个窗口。 |
| [179](../results/179-images.json) | 提前关闭 LARB9 时钟后，MM2 第一次隔离请求未收到应答。驱动保留供电，阻止继续操作。 |
| [180](../results/180-images.json) | 让 LARB9 和 LARB11 时钟保持到隔离完成，DIP 冷、热各一次通过。94 个端口，7 个 DMA 客户端，9 次映射，共 36 页。两路显示取数仍为直接寻址，退出后又完成 250 帧，测试中分带超时没有增加。 |
| [180 的应用检查](../results/180-camera.json) 和 [181](../results/181-camera.json) | 先后遇到 CCU 启动和自动曝光初始化崩溃。临时关闭 CCU 管理器没有解决自动曝光依赖，实验后已清除该设置。 |
| [182](../results/182-ccu.json) | 两个独立的 CCU DMA 组建立成功，四个专用端口均检查过。 |
| [183](../results/183-ccu.json) | 在 ARC 核暂停时逐字核对 13,530 个 SRAM 字，另核对 663,812 字节的外部固件段。 |
| [184](../results/184-ccu.json) | 原厂固件通过两个初始化阶段，产生两次实际中断。IPC 结构位置检查拒绝了首次启动。配套 ELF 的 36 字节控制块位于数据区偏移 0xce88。 |
| [185](../results/185-camera.json) | [独立启动与原厂服务启动](../results/185-ccu.json)都成功，原厂服务完成五次 IPC。主摄配置 640 × 480 YUV 成功。应用没有发起取帧请求，关闭会话超时，RAW A 没有满足空闲条件，重启后回收。 |
| [186](../results/186-camera.json) | 支持读取传感器当前时序后，原厂服务开始请求设置曝光。该请求失败，尚未进入彩条模式，退出时电源和内存全部释放。 |
| [187](../results/187-camera.json) | IIC 只接受待机配置，拒绝了曝光与增益的分组写入。服务仍在运行，传感器没有输出。 |
| [188](../results/188-camera.json) | 相机与 IIC 共用配套的模式表后，主摄接受曝光和增益，Camera2 成功配置并提交一次 640×480 请求。启动模式读回失败，应用缓冲区映射连续失败 9 次，服务退出并重启。RAW A 有 7 次中断，但帧开始和帧完成计数都为零。 |

### 检查硬件信息

[MDP 查询表](chopin-cmdq-data.h)由配套的 MediaTek 源码和设备树生成。原驱动绑定在 `mdp_rdma0@1f006000`，显示控制器另有一套事件编号。用[只读程序](../test/camera-mdp.c)在[原内核](../results/stock-mdp-layout.json)上读取能力位与布局，事件表、子系统表和整个结构的 CRC32 分别为 `06d86da4`、`b31170f3`、`d14db542`。查询通过只能证明布局一致。是否成功处理图像需要另外验证。

## 内存、固件与关断

- [普通相机地址区](camera-memory.md)内的两个 64 MiB 窗口由 Google 的 MediaTek IOMMU 驱动单独分配。CCU 的 DDR 使用 LARB13 端口 9、10，控制缓冲区使用 LARB14 端口 4、5。旧接口的虚拟端口 736 和 704 分别指向它们。映射时逐页对照原始缓冲区和共享页表，测试结束后再次检查两边已撤销映射。
- [原内核实测](../results/183-stock-ccu.json)使用 8 MiB 固件区、4 MiB 控制区和 8 MiB CPU 参考区。控制区开头是两块各 1 MiB 的日志缓冲区。硬件中断号为 361，高电平触发。参考测试只配置主摄输出，未下发取帧请求。
- 使用同一台设备的私有 `/vendor/firmware/lib3a.ccu`。打包时设置 `CHOPIN_CCU_FW` 指向本地文件。打包工具和模块都会检查 SHA-256，模块另行检查架构、入口和四个加载段。固件、校准数据、用户缓冲区内容均不随仓库分发。
- [控制器启动](chopin-ccu-boot.h)会先做单独的启动与关断检查。中断处理只在控制器上电时读状态。固件返回的通信区位置要匹配配套 ELF，随后才允许[原厂相机进程](chopin-ccu-hal.h)使用该接口。
- 关闭时先等相机文件和映射释放，停止 CCU 和取景，等待传感器时序空闲，再复位 RAW 和 CAMSV。设备仍在工作时不会撤销其正在使用的内存。遇到关断错误需要检查记录并恢复到正常启动状态。

## 离线检查

这些检查使用寄存器模型和实际驱动代码。带文件参数的脚本还需要配套的本地源码或固件。

```sh
python3 test/camera-wiring.py "$STOCK_LIVE_DTB" "$MERGED_DTB" --memory
python3 test/camera-domain.py
python3 test/camera-raw.py
python3 test/camera-routes.py
python3 test/camera-image.py
python3 test/camera-irq.py
python3 test/camera-event.py
python3 test/camera-abi.py
python3 test/camera-dma.py
python3 test/camera-heap.py
python3 test/camera-dip.py
python3 test/camera-ccu.py "$CHOPIN_CCU_FW"
python3 test/camera-loader.py
python3 test/camera-ccu-boot.py
python3 test/camera-ccu-hal.py
python3 test/camera-standby.py
python3 test/camera-preview.py
python3 test/camera-bus.py
python3 test/camera-mdp.py
python3 tools/camera-mdp.py "$MDP_SOURCE" "$LIVE_DTS" chopin/chopin-cmdq-data.h --check
python3 tools/camera-dip.py "$DIP_SOURCE" chopin/chopin-dip-settings.h --check
python3 tools/camera-modes.py "$IMGSENSOR" chopin/chopin-sensor-modes.h --check
```
