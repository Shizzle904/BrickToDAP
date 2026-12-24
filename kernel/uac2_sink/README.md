# usb_f_uac2：只收音的 USB 声卡内核模块

DAC 模式用：电脑把掌机认成 USB 声卡，掌机从 ALSA 声卡 `UAC2_Gadget` 录到电脑的声音。
适用内核：Trimui Brick 原厂 `4.9.191 #860`（vermagic `4.9.191 SMP preempt mod_unload aarch64`）。

与内核自带 `f_uac2.c` 的区别：只占一个等时端点（掌机的 USB 控制器只有一个），同步方式改为自适应，
按采样率自动缩短传输间隔，录音缓冲从 64 KB 加到 256 KB（384 kHz / 32 位时从 21 毫秒加到 85 毫秒，见 `u_audio.patch`）。configfs 属性：`c_chmask`、`c_srate`、`c_ssize`（2/3/4 字节）、`c_auto`、`req_number`，以及只读的 `c_now`。

## 由电脑选择格式（`c_auto`）

- 第 0 位（1）：采样率由电脑选，提供 44.1 kHz 到 `c_srate` 之间的常用值；第 1 位（2）：位深由电脑选，提供 16 / 24 / 32 位；3 = 两者都由电脑选；0 = 固定格式。
- `c_now` 是当前格式：`采样率 每样本字节数 是否正在传输`。
- 电脑换格式时，正在进行的录音会停止（读取返回 `EBADFD`），应用要按 `c_now` 重新打开。重新打开之前收到的声音会丢掉。
- 三种位深共用同一个端点描述符，因为 4.9 内核的 `config_ep_by_speed()` 只按端点地址查找。所以传输间隔按最大格式定，低采样率时中断也同样频繁。

## 编译（Debian 12 x86-64 容器，本目录挂载为 `/w`）

1. 从掌机取 `/proc/config.gz`，解压为 `/w/device.config`；取启动分区镜像为 `/w/boot.img`（两者都不入库）。
2. `bash setup.sh`：装依赖、取 4.9.191 源码和 Linaro GCC 7.4.1。
3. `bash build.sh`：产物在 `/w/ko/`，并核对所需内核符号是否都在掌机内核里。

## 模拟测试

`bash sim/mk.sh && bash sim/all.sh f1 f2 f3`：在 QEMU 里启动 `boot.img` 中的掌机原版内核，
用打过补丁的 `dummy_hcd` 同时扮演电脑和 USB 控制器，播放逐帧编号的数据并检查录到的每一帧。
`f*` 为各采样率，`a1`–`a5` 为由电脑选择格式（逐一切换、录音中切换、连续快速切换、切换时插拔），`fs` 为全速 USB，`s1`–`s3` 为反复启停、插拔、重载，`long` 为 10 分钟连续播放。

模拟测不到：掌机真实 USB 控制器的收发、Windows 驱动的识别、时钟偏差。

## 真机试验

把 `usb_f_uac2.ko`、`dactest.sh` 放进掌机 `/tmp/dactest`，运行 `sh dactest.sh on 96000 3`，结束用 `off` 还原。
Windows 端用 `sim/win_play.cs`（csc 编译）以 WASAPI 独占模式播放编号数据，掌机端用 `arecord | snd chk` 核对。
长时间核对用 `sim/gaps.c 秒数 每样本字节数 采样率`（自己录音，因为 `arecord` 最高只到 192 kHz）：列出每个断点的时间和帧号。断点若是「倒退 1920 帧」，说明电脑的播放线程醒晚了、
旧缓冲被重播，不是掌机丢数据；`win_play.cs` 会同时打印醒晚的时刻，也能用最后一个参数故意制造卡顿来对照。
不要用 PortAudio 做这项核对：它的独占模式会重复写旧缓冲，看起来像丢数据。

注意：掌机内核只支持一个 gadget，绝不能在 configfs 里新建第二个，否则之后一连接 USB 就会崩溃。