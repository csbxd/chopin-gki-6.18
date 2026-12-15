# Chopin 的 ISP6s 和相机控制器

本页记录 Android 17、6.18.67、4 KiB 页的实验分支。相机驱动与板级设备树需要配套。以下阶段都保留引导程序的双路显示，普通开机不会自行启动传感器。

## 2026 年 12 月 15 日交接

**主摄单帧测试已通过，连续预览还没通过。** 这里使用传感器内置图案。尚未验证普通拍照、视频、前摄出帧或完整的日常相机功能。

| 构建 | 真机证据和限制 |
|---|---|
| 100 | [第 194 轮](../results/194-camera.json)收到第一帧 640×480 YUV 和完成回调。三次 WROT0 完成，厂商服务未重启。正常关闭时 RAW A 时序未空闲，驱动保留映射直到重启。 |
| 101 | [第 195 轮](../results/195-camera.json)取景关闭时等到帧边界，单帧回调、设备关闭、11 路复位和映射回收均完成。过程中仍有一次 HAL 复位返回忙。[二次处理](../results/195-transfer.json)从首帧输出读入，目标是另一块缓冲区。该任务未执行，应用收帧还不能证明最终像素正确。 |
| 101 连续取帧 | [12 帧请求](../results/195-burst.json)仅收到首帧，第二帧等待 RSC 超时。临时[关闭多帧降噪](../results/195-burst-no3dnr.json)仍超时，发现追加的一步 COLOR0 操作。全部临时属性已恢复。 |
| 102 | 源码 `61689f0` 增加 422 步变体和 200 步的 RDMA2 / WROT2 路径。[48 个模块签名](../results/196-signatures.json)已核对，尚未刷入，也没有实机第 196 轮结果。 |

下一次上机先核对七个事件，再检查单帧的两次任务是否均有完成回执、五块写出是否都已完成、相机关闭后能否释放全部资源。随后检查连续帧时序与测试图案。RSC 的 IPE 电源域、LARB20 端口、硬件执行和队列接口仍待适配。不要把实验结果当作稳定版更新。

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
| [189](../results/189-camera.json) | 170 个映射最高占用 133,256 KiB，超过旧的 128 MiB 会话上限。提高会话映射额度、区分复用的描述符并恢复两个闲置 DIP 核后，映射、ISP 导入与 DIP 的错误计数都为 0。原厂服务在设置图形缓冲区状态时退出。主摄的 0x5081 读回 0，未开启传输。 |
| [190](../results/190-camera.json) | 主摄以 4624×3472 输出内部测试图案。RAW A 收到 284 次中断，包含 31 次帧开始与 11 次第一阶段软件完成事件，DMA 错误为 0。未向应用交付 YUV。服务在 AI 白平衡加载模型时退出，MDP 也缺少回读申请和任务执行接口。RAW A 等待帧结束超时，驱动保留内存和供电直到重启。 |
| [191](../results/191-camera.json) | 在传感器仍有帧同步时关闭取景，时序发生器状态从 2 变为 1。11 路完成复位，175 个映射归零，529 次 ISP 导入全部释放。相机关电后打开显示设置并返回，[新增 279 帧](../results/191-cam-display.json)。 |
| [192](../results/192-camera.json) | 在 M4U1 的 LARB2 上只启用 WROT0 的 66 号端口。它两次完成 DMA 映射、逐页对照和撤销。首次观察到[后处理请求的操作顺序](../results/192-mdp-preview.json)。三次被拒的复位都发生在 RAW A 已设置时序模式、取景仍关、时序处于空闲状态时。 |
| [193](../results/193-camera.json) | 12 次复位、400 个回读槽分配和释放均通过。三块图像分别宽 266、262 和 112 像素，高度均为 480。Y 与交错色度的行跨度都是 640 字节，两者的横向偏移均为 0、266、528。核对了输入命令和两平面的地址范围，尚未执行后处理。 |

第 190 轮的 [MDP 能力与设备信息](../results/190-mdp-probe.json)和[图形缓冲区状态读写](../results/190-meta-probe.json)与同一手机的 4.14 结果一致。[中断统计](../results/190-irq.json)将 RAW 的 SOF、SW_PASS1_DONE 与应用收到的图像分开计数。关停传感器后打开显示设置并返回，界面又[完成 170 帧](../results/190-cam-display.json)，双路显示无校验失败。该次采样时 RAW 电源仍保留。

### 测试图案与图形缓冲区

主摄和前摄各自的初始化表分别把 0x50C1 和 0x5081 清零。配套主摄源码在开启测试图案时也访问 0x5081，但在本机上写入 9 后读回 0。[LineageOS 的 OV64B40 实现](https://github.com/LineageOS/android_kernel_xiaomi_mt6785/blob/f97aad3ac38091d7e18adcdf822b0e5d3082a43a/drivers/misc/mediatek/imgsensor/src/mt6785/ov64b40ofilm_mipi_raw/ov64b40ofilm_mipi_raw.c#L1636-L1647)和 [vivo 的同型号实现](https://github.com/vivo-source-mirror/Y53s/blob/2b1b1f054ccce7ed551137f0eb1d0cce6976f2aa/drivers/misc/mediatek/imgsensor/src/common/v1_1/ov64b40_mipi_raw/ov64b40mipiraw_Sensor.c#L6031-L6045)都向 0x50C1 写入 1。第 96 版开始按摄像头选择测试寄存器。传感器控制器和 IIC 适配器都需要看到正确的读回结果才允许开启测试流。相机测试程序只记录尺寸、完成状态和亮度统计，不保存图像。

[原厂图形库的独立对照](../results/189-metadata.json)显示，同一测试程序在第 189 轮读取和写入图形状态时返回 −6，原内核可以写入、读回、恢复数值并保持其他缓冲区不变。第 96 版增加 64 字节的状态记录，按打开的 GED 会话和 DMA-BUF 对象区分，关闭后释放。只处理相机实际使用的第 2 区，不实现 GPU 性能调节。

### 检查硬件信息

第 191 轮只关闭厂商 AIGA 分支时，AISA 仍尝试启动神经网络，服务因此退出。在同一内核上关闭两条分支后，[另一次预览](../results/191-camera-ai.json)新增 342 次帧开始和 336 次第一阶段软件完成，未记录 DMA 错误。申请的回读槽数超过 128 个。原厂服务请求一条具有 421 个操作的处理任务，涉及 DIP、缩放、锐化、色彩处理和 WROT0。内核尚未执行，S_MSF 等待超过 10 秒后服务重启。两个临时属性均恢复原值。

[MDP 查询表](chopin-cmdq-data.h)由配套的 MediaTek 源码和设备树生成。原驱动绑定在 `mdp_rdma0@1f006000`，显示控制器另有一套事件编号。用[只读程序](../test/camera-mdp.c)在[原内核](../results/stock-mdp-layout.json)上读取能力位与布局，事件表、子系统表和整个结构的 CRC32 分别为 `06d86da4`、`b31170f3`、`d14db542`。查询通过只能证明布局一致。是否成功处理图像需要另外验证。

## 内存、固件与关断

- [普通相机地址区](camera-memory.md)内的两个 64 MiB 窗口由 Google 的 MediaTek IOMMU 驱动单独分配。CCU 的 DDR 使用 LARB13 端口 9、10，控制缓冲区使用 LARB14 端口 4、5。旧接口的虚拟端口 736 和 704 分别指向它们。映射时逐页对照原始缓冲区和共享页表，测试结束后再次检查两边已撤销映射。
- [原内核实测](../results/183-stock-ccu.json)使用 8 MiB 固件区、4 MiB 控制区和 8 MiB CPU 参考区。控制区开头是两块各 1 MiB 的日志缓冲区。硬件中断号为 361，高电平触发。参考测试只配置主摄输出，未下发取帧请求。
- 使用同一台设备的私有 `/vendor/firmware/lib3a.ccu`。打包时设置 `CHOPIN_CCU_FW` 指向本地文件。打包工具和模块都会检查 SHA-256，模块另行检查架构、入口和四个加载段。固件、校准数据、用户缓冲区内容均不随仓库分发。
- [控制器启动](chopin-ccu-boot.h)会先做单独的启动与关断检查。中断处理只在控制器上电时读状态。固件返回的通信区位置要匹配配套 ELF，随后才允许[原厂相机进程](chopin-ccu-hal.h)使用该接口。
- 关闭时先等相机文件和映射释放，停止 CCU 和取景，等待传感器时序空闲，再复位 RAW 和 CAMSV。设备仍在工作时不会撤销其正在使用的内存。遇到关断错误需要检查记录并恢复到正常启动状态。

### 主摄测试预览

第 100 版加入单独启用的 `tiles` 路径。它只接受配套原厂服务在内置测试图案模式下提交的主摄 640×480 请求。软件核对[固定操作顺序](chopin-cam-order.h)、输出覆盖范围和当前会话内的 DMA-BUF 映射，随后使用有序的 CPU 写入和 GCE-M 真实事件。该路径没有实现通用命令队列调度。

每块图像在互斥器触发前清除旧事件，等待 WROT0 帧开始、DIP 线程 0 完成和 WROT0 写出完成。三个逻辑编号依次是 14、43、33，设备树映射到事件 272、33、291。只有三次写出全部完成且设备恢复空闲，才向提交任务的文件返回可领取一次的任务编号。超时后保留正在使用的缓冲区。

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
python3 test/camera-meta.py
python3 test/camera-link.py
python3 test/camera-run.py
python3 tools/camera-mdp.py "$MDP_SOURCE" "$LIVE_DTS" chopin/chopin-cmdq-data.h --check
python3 tools/camera-dip.py "$DIP_SOURCE" chopin/chopin-dip-settings.h --check
python3 tools/camera-modes.py "$IMGSENSOR" chopin/chopin-sensor-modes.h --check
```
