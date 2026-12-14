# Android 17 显示、蓝牙和扬声器

仅适用于已核对设备树、启动分区和回退镜像的 8 GiB 国行 chopin。沿用 [lab20 的 GKI 配置](gki-layout.md)和 [lab21 的 G77 显示栈](panfrost.md)。各项记录对应不同开机轮次。

## 实测

| 路径 | 观测和边界 |
|---|---|
| [112 显示](../results/112-display.json) | 直接使用引导程序交接的缓冲区，每行 4,352 字节。设置页滑动 158 帧中 4 帧卡顿，耗时中位数 6 毫秒，P90 为 10 毫秒。SurfaceFlinger 截图与回读的 2,592,000 个像素中有 2,591,520 个相同，内部取样区全部相同。未测面板实际刷新率。 |
| [113 蓝牙](../results/113-bt.json) | 补齐连接驱动初始化回调，经 BTIF 和 stpbt 接入 ROM。开机 29.63 秒时采到 ON，发送和接收 DMA 中断分别为 101 和 279 次。未与外设配对。 |
| [114](../results/114-rom.json) 和 [115 声卡](../results/115-alsa.json) | 第一次左侧功放中断脚仍为输出。显式设置两路输入、上拉和共享复位后识别到两颗 CS35L41 B2。分别送入一秒静音和低幅度样本，各有 96 次 AFE 中断。 |
| [116 系统媒体](../results/116-speaker.json) | 无特权应用在 1,049 毫秒内播放完 48,000 帧。媒体路由指向内置扬声器，AFE 中断增加 128 次，音频服务没有重启。混音器继续填充至待机期限，HAL 累计 194,400 帧。没有独立声学确认。 |

第 116 轮是 6.18.67、Android 17、KMI generation 6、4 KiB 页。[10,049 个符号](../results/116-kmi.json)的 CRC、提供方、导出类型和命名空间保持一致。清单以外增加 231 个导出，另有 10 个 Rust 符号的 CRC 变化。未删除原有导出。[17 个结构](../results/116-layout.json)的大小和原有 1,076 个成员偏移均不变。[STG 对照](../test/gki-direct.diff)仍列出保留空间的使用和新增类型定义。以上检查不代表 Google 认证。

## 重建

按 [无线驱动说明](wlan.md)准备同一版本的驱动归档和匹配的本地固件。以下两个归档只引入蓝牙传输、声卡和时钟所需的文件。工具会核验完整归档的 SHA-256。

```sh
rev=db705ec9e0791ddf3792f6dcd66daa8e9ae55f40
export CHOPIN_BT_TAR="$PWD/chopin-btif.tar"
export CHOPIN_AUDIO_TAR="$PWD/chopin-audio.tar"
git -C "$DONOR" archive "$rev" drivers/misc/mediatek/btif > "$CHOPIN_BT_TAR"
git -C "$DONOR" archive "$rev" \
  drivers/clk/mediatek/clk-mt6893-afe.c drivers/clk/mediatek/clk-mt6893-apmixedsys.c \
  drivers/clk/mediatek/clk-mt6893-topckgen.c include/dt-bindings/clock/mediatek,mt6893-clk.h \
  sound/soc/mediatek/mt8192/mt6893-mt6359.c > "$CHOPIN_AUDIO_TAR"
export CHOPIN_GUESTS=layout CHOPIN_ROM=1 CHOPIN_DIRECT=1
VARIANT=chopin BAKASU_SRC="$BAKASU" bash "$PROJECT/tools/build-gki.sh" "$KERNEL" "$PWD/media-dist"
```

在匹配的 ROM 构建目录中，从 Ninja 提取 32 位 vendor 版 audio.primary.default 的编译、链接和剥离符号三条命令。用 `python3 "$PROJECT/tools/audio-hal.py" "$COMMANDS" "$STAGE/audio"` 生成 tinyalsa 播放库。它只支持常规双声道混音输出，采集接口返回 ENODEV。蓝牙和 USB 的独立策略沿用 ROM。给 software-vendor.py 增加 `--speaker`，与 G77、linear 和 compat 放在同一组输出目录。

打包时给 tools/pack-host.sh 设置 `LOAD_GPU=1 LOAD_AUDIO=1`。一级启动核对声卡 ID 及 PCM 播放设备后，才从只读 EROFS 绑定该播放库和策略。单独测试驱动时可省略 LOAD_AUDIO，登录后用 tools/attach-audio.py 加载。电源、功放的元件参数和中断接线以本机设备树为准。功放供电仍由启动固件维持。

## 应用验证

用 tools/build-audio-test.sh 指定一个不存在的 APK 输出路径，使用 Android SDK 36 和临时签名。先确认同包名应用尚未安装、系统没有其他媒体播放。安装测试包后运行 `am instrument -w org.chopinlab.speakerprobe/.Probe`。它只选择内置扬声器，先填静音，再按左右声道发送带淡入淡出的低幅度信号，音量系数为 0.1。无需联网或麦克风权限。测试完成后卸载。

tools/speaker-proof.py 对照同一目录内的私有采集。pre 和 post 各含监控状态、asys-isr 行、audioserver 与音频 HAL 的两个 PID，post 另含 SELinux 状态。app 保存应用输出，flinger 为返回待机后的媒体混音器状态，proof 为 ChopinPCM 日志。仅提交汇总数据。
