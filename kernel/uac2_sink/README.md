# usb_f_uac2：只收音的 USB 声卡内核模块

DAC 模式用：电脑把掌机认成 USB 声卡，掌机从 ALSA 声卡 `UAC2_Gadget` 录到电脑的声音。
适用内核：Trimui Brick 原厂 `4.9.191 #860`（vermagic `4.9.191 SMP preempt mod_unload aarch64`）。

与内核自带 `f_uac2.c` 的区别：只占一个等时端点（掌机的 USB 控制器只有一个），同步方式改为自适应，
按采样率自动缩短传输间隔。configfs 属性：`c_chmask`、`c_srate`、`c_ssize`（2/3/4 字节）、`req_number`。

## 编译（Debian 12 x86-64 容器，本目录挂载为 `/w`）

1. 从掌机取 `/proc/config.gz`，解压为 `/w/device.config`；取启动分区镜像为 `/w/boot.img`（两者都不入库）。
2. `bash setup.sh`：装依赖、取 4.9.191 源码和 Linaro GCC 7.4.1。
3. `bash build.sh`：产物在 `/w/ko/`，并核对所需内核符号是否都在掌机内核里。

## 模拟测试

`bash sim/mk.sh && bash sim/all.sh f1 f2 f3`：在 QEMU 里启动 `boot.img` 中的掌机原版内核，
用打过补丁的 `dummy_hcd` 同时扮演电脑和 USB 控制器，播放逐帧编号的数据并检查录到的每一帧。
`f*` 为各采样率，`fs` 为全速 USB，`s1`–`s3` 为反复启停、插拔、重载，`long` 为 10 分钟连续播放。

模拟测不到：掌机真实 USB 控制器的收发、Windows 驱动的识别、时钟偏差。