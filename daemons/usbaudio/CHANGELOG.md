# Changelog

All notable changes to **UsbAudioBrick** are documented in this file.  
This project adheres to [Semantic Versioning (SemVer)](https://semver.org/).

## [Monorepo v0.1.0 – v0.1.1] - 2026-12-19

> 自 BrickToDAP monorepo `f9a46bf` 重组后随覆盖包发布；整合级变更记录以根 `README.md` 版本记录为准。

### Fixed
- **守护空转（`20f09b5`）**：插着 USB DAC 时 60ms 轮询只镜像 keymon 共享内存音量；卡扫描、路由文件加锁与混音器读取降为 1s 一次（DSD 直通时 250ms），插拔/路由/EQ 重载/静音仍经 inotify/ALSA poll 即时响应。

---

## [2.0.1] - 2026-12-13

### Fixed
- **全局消除 TrimUI Brick 开启 Wi-Fi 时 USB DAC 的间歇性轻微卡顿**：
  - 实机定位原厂内核默认 `console=ttyS0,115200 loglevel=8` 会在 `xradio` Wi-Fi 驱动输出 `<3>` 警告日志时触发 30～46 ms 的串口轮询关中断忙等，导致 USB EHCI/OHCI 等时音频队列偶发抽空（且不触发 ALSA XRUN）。
  - 在 `pkg/scripts/daemon.sh` 的 `do_start()` 入口新增 `silence_serial_printk()`，开机自启（`boot`）与守护进程启动（`start` / `restart`）时自动将 `/proc/sys/kernel/printk` 静默至 `1 4 1 7`（仅屏蔽未接线的 `ttyS0` 串口输出，完整保留 `dmesg` 日志与 `KERN_EMERG` 崩溃输出），全局保护所有使用 USB DAC 的系统应用与播放器。

---

## [2.0.0] - 2026-12-13

### Major Architecture Upgrade
- **内置声卡（Allwinner A133P `audiocodec`）24-bit 无损直通接管与全志硬件 MSB 对齐修复**：
  - 实机定位全志 `sun50iw10-codec` 24-bit 硬件寄存器 `SUNXI_DAC_FIFOC [0x010] = 0x00004030`（`TX_FIFO_MODE = 00`）读取高 24 位 `TXDATA[31:8]`，而标准 ALSA `S24_LE` 位于低 24 位 `[23:0]` 导致 `-48.16 dB` 衰减无声的底层怪癖。
  - `libasound_module_pcm_usbeq.so` 正式放行内置 `audiocodec`，新增 `SND_PCM_FORMAT_S24_LE` 64-bit 交错立体声快速路径，并对 `audiocodec` 直连 `hw` 的 `S24_LE`（旁路与 EQ 启用态）自动执行无损 `<< 8` 左对齐写回 `TXDATA[31:8]`，实现真正满幅 0 dBFS、零 bit 损失的 24-bit `44.1 / 48 / 96 / 192 kHz` 独占直通（`44.1 kHz` 精确锁相 `22.5792 MHz` 0 ppm 独立 PLL 时钟）。
- **USB DAC 与内置声卡「设备绑定独立全局 EQ」**：
  - 采用双隔离共享内存：`/tmp/usbeq_params.bin`（USB DAC，维持 `USBEQ_ABI_VER = 1` 完整前向兼容）与 `/tmp/usbeq_builtin_params.bin`（内置 `audiocodec`，强制禁用软件音量降级以避免与系统 `keymon` 冲突）。
  - `settings.json` 在保留顶层 USB EQ 配置的同时新增独立 `"builtin_eq"` 节点，两个设备的 EQ 开关、10 段曲线、GEQ/PEQ 模式与预设记忆完全隔离、互不覆盖。
  - `usbaudio_ui` 新增「当前编辑目标（USB DAC / 内置声卡）」自动识别与一键切换（控制页、`Menu` 弹窗或预设页 `R2`），试听音源跟随当前编辑目标设备，未接 USB DAC 时「DAC 详情」页展示内置声卡实时 `hw_params` 与能力参数。
- **非自制播放器全局 64-bit EQ（`PlaybackDmix` 上游挂载）**：
  - `daemon.sh install_eq` 在 `/etc/asound.conf` 中新增 `pcm.!Playback` 接管（`plug → usbeq(audiocodec) → softvol → PlaybackDmix`），使 RetroArch、模拟器、Ports 与系统应用无需独占即可享受系统级 10 段 64-bit EQ 且杜绝双重 EQ；安装插件升级为 `.tmp` + `mv -f` 原子替换。
- **3.5mm 耳机孔只读实时监听**：
  - `usbaudio_daemon` 只读监听 `Audio Jack`（`/dev/input/event2`，严禁 `EVIOCGRAB` 以不干扰原厂喇叭/耳机自动切换），向 `/tmp/usbaudio_state.json` 增补 `builtin_card_index`、`builtin_rates`、`builtin_formats`、`hp_plugged`、`builtin_eq_enabled` 与 `builtin_dmix_eq_hooked`，供 **`SonataBrick >= v1.3.0`** 与 **`KikoeruBrick >= v1.6.0`** 联动调用。

---

## [1.2.0] - 2026-12-12

### Added & Fixed
- 全声卡顺序兼容（冷启动 `card 0` + 热插拔 `card 1`）与 `libshmvar.so` 系统音量双向同步。
- USB DAC / 线控 HID 实体按键捕获（音量键 + `PLAY/PAUSE` 1x/2x/3x 多击联动播放器）。
- ALSA EQ 插件 `S32_LE / S24_3LE` 无降级链接、原生 DSD 透传及 `/tmp/usbaudio_usbdsd.lock` 协同。
- UAC2 Raw DSD 描述符解析与 DAC 详情页 DSD64~256 精准档位展示。

---

## [1.1.0] - 2026-12-02

### Added
- **新增「DAC 详情」独立分页 & 顶栏 `DAC` 高亮徽章**：
  - 实时解析 `/proc/asound/card<N>/usbid`、`stream0`、`pcm0p/sub0/hw_params`，完整展示设备型号、USB VID:PID、混音器 dB 量程、实时硬件链路状态、支持采样率汇总及全部 `Playback Altsets` 格式/位深、声道数、采样率与无损 PCM 比特率（kbps）。
- **全局 ALSA `pcm.!plughw` 接管**：
  - `daemon.sh install_eq` 在 `/etc/asound.conf` 中同时挂载 `pcm.!hw` 与 `pcm.!plughw`，使通过 `plughw:1,0` 打开 USB DAC 的应用（如 `KikoeruBrick v1.4.0+`）同样享受全局 64-bit EQ 与软件音量降级。
- **守护状态文件联动字段补全**：
  - `/tmp/usbaudio_state.json` 新增只读字段 `appdir` 与 `supported_rates`，方便外部联动应用定位配置并适配 DAC 原生采样率。
- **采样率对齐的自动防削波（`eq_compute_effective_preamp_db_sr`）**：
  - 按音频流实际采样率（`44.1k / 48k / 96k` 等）精确计算高频架式滤波峰值增益，并新增宿主机多采样率单元测试。

### Changed
- **ALSA EQ 插件 DSP 热循环深度优化与音质打磨（`pcm_usbeq.c`）**：
  - 活跃频段压缩（Active Band Compaction），彻底跳过零增益或未启用频段；
  - 交错立体声（`S16_LE` / `S32_LE` / `FLOAT_LE`）分块寄存器缓存快速路径，显著降低 408 MHz 息屏播放 CPU 负载；
  - 反非规格化数（Denormal）清零防护、8ms 增益平滑斜坡（防拉链杂音）、0.96 柔和防削波软限幅及 `S16_LE` 输出 TPDF 三角抖动。
- **深度调优 7 套内置 EQ 预设曲线**：
  - 采用目标频段强化 + 掩蔽频段削减的对称塑形（峰谷跨度 `7.5~12 dB`），使平直原声、哈曼目标、低频增强、人声清晰、复古暖声、通透解析、深夜轻听的听感差异显著增强。

---

## [1.0.0] - 2026-12-01

### Added
- 首个稳定版本：事件驱动 Type-C 硬件音量同步守护（`usbaudio_daemon`）、3 种音量曲线、软件音量降级、系统级 10 段 ALSA EQ 插件（`libasound_module_pcm_usbeq.so`）、3 标签页 SDL2 图形界面、GEQ/PEQ 双模式、7+4 预设管理与 48kHz 机内试听音源。
