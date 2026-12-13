# 通过 USB 为两个来宾提供 IPv4 外网

在已激活的 lab15 A 槽宿主上，先按[启动说明](reentry.md)启动 Alpine-KVM 和 alpine-ds。需要可执行特权命令的 USB ADB、已配置的两个网桥和来宾转发规则。联网的 Linux 电脑需有 Python 3、ADB、支持静态链接的 AArch64 GCC、passt 和 systemd 用户会话。测试还要求电脑和两个来宾有 curl、gzip 和 sha256sum。

在仓库根目录用普通用户执行，替换设备序列号。

```sh
export ANDROID_SERIAL='<adb serial>'
tools/usb-network.sh start
tools/usb-network.sh status
tools/usb-network.sh test
tools/usb-network.sh stop
```

需要保持联网时跳过最后一行。也可用 foreground 在前台运行。status 只报告电脑上的临时服务状态。test 比较电脑、虚拟机和容器下载的同一份 Alpine 索引，检查 HTTPS、gzip 和 SHA-256，不安装软件。启动工具只在新启动的虚拟机时间明显落后且手机与电脑时钟接近时向前校时。

手机端按源地址和入网桥为两个来宾选择路由表 6195，通过临时 TAP 和 ADB 连接电脑上的 passt。保留 Android 默认路由，不开启电脑入站端口。过滤部分特殊地址范围，限可信来宾使用。需要保持 USB 和电脑联网，服务不会随登录自启。停止来宾后服务会退出。建议拔线前先执行 stop，未验证直接拔线能否完整清理手机临时文件。

[五轮实测](../results/97-uplink.json)中，三端每次下载的 488190 字节均一致。开启外网后又测了三轮来宾互通。首次退出时检查过早，DroidVM 添加的网桥路由尚未撤回。改为等待它自行撤回后，定时退出、手动停止、停止来宾三种路径均清理成功。重复启动被拒绝。来宾冷启并重连后，下载和本地互通再次通过。
