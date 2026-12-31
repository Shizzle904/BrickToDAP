<h1 align="center">BrickToDAP</h1>

<p align="center">
  把 <strong>TrimUI Brick (<code>TG3040</code> / Allwinner A133P / Stock OS)</strong> 变成纯粹 Hi-Fi 数字音乐播放器（DAP）的桌面与影音系统<br/>
  A stock-OS overlay that turns the <strong>TrimUI Brick</strong> into a dedicated Hi-Fi digital audio player
</p>

<p align="center">
  <img alt="version" src="https://img.shields.io/badge/version-v0.2.0-ff8a65" />
  <img alt="platform" src="https://img.shields.io/badge/TrimUI%20Brick-Stock%20OS%201.1.0%20%7C%201.1.1-37474f" />
  <img alt="abi" src="https://img.shields.io/badge/aarch64-GLIBC%20%E2%89%A4%202.27-546e7a" />
  <img alt="lang" src="https://img.shields.io/badge/UI-%E7%AE%80%E4%BD%93%E4%B8%AD%E6%96%87%20%7C%20English-78909c" />
</p>

<p align="center">
  <a href="#简体中文"><strong>简体中文</strong></a> · <a href="#english"><strong>English</strong></a>
</p>

---

<a id="简体中文"></a>

## 简体中文

BrickToDAP 以「原版系统覆盖包」安装：**不刷机、不改分区**，开机时替换为自定义桌面，原厂界面随时一键找回。

- **桌面 `bricktodap`**：应用启动、正在播放栏、快捷菜单、Wi-Fi 与 USB 传歌。
- **三大影音应用**：Sonata（本地无损 / DSD）、Kikoeru（局域网音声）、Jellyfin（串流与离线影库）。
- **系统设置与工具**：系统、Wi-Fi、蓝牙、EQ、Tailscale、电源、开机加速、存储清理与诊断包。
- **四大常驻服务**：`usbaudio`、`btaudio`、`powertuner`（含主题 OSD 与悬浮控制中心）、`tailscale`（可选）。

> 本仓库合并自原 7 个独立项目（SonataBrick / KikoeruBrick / JellyfinBrick / UsbAudioBrick / BtAudioBrick / PowerTunerBrick / TailscaleBrick）。**仅发布整合覆盖包**；`build/build_standalone.sh` 未经验证，旧独立仓库已停止更新。

### 📸 界面预览

| 桌面 | Sonata · 本地音乐 | Kikoeru · 局域网音声 |
| :---: | :---: | :---: |
| ![桌面](docs/screenshots/desktop-turntable.jpg) | ![Sonata 播放页](docs/screenshots/sonata-turntable.jpg) | ![Kikoeru 播放页](docs/screenshots/kikoeru-player.jpg) |

> 截图里的专辑、作品、封面、人名和歌词均为程序生成的演示内容。

<details>
<summary>🎨 <strong>桌面：其他布局与配色（5 套布局 × 8 套配色，可自由组合）</strong></summary>

| CD 盒 · 曜石 | 磁带机 · 黑胶 | 杂志 · 纸本 |
| :---: | :---: | :---: |
| ![CD 盒](docs/screenshots/desktop-jewel-cd.jpg) | ![磁带机](docs/screenshots/desktop-cassette.jpg) | ![杂志](docs/screenshots/desktop-magazine.jpg) |
| **花信 · 樱夜** | **桌面卡片编辑** | |
| ![花信](docs/screenshots/desktop-petal.jpg) | ![卡片编辑](docs/screenshots/home-card-editor.jpg) | |

</details>

<details>
<summary>🎵 <strong>Sonata：其他布局（每套都有播放页和曲库页，也可单独覆盖桌面主题）</strong></summary>

| CD 盒 · 播放页（透视翻盖） | 磁带机 · 播放页（透明水晶壳） | CD 盒 · 唱片架 |
| :---: | :---: | :---: |
| ![Sonata CD 播放页](docs/screenshots/sonata-jewel-cd.jpg) | ![Sonata 磁带机](docs/screenshots/sonata-cassette.jpg) | ![Sonata CD 唱片架](docs/screenshots/sonata-cd-rack.jpg) |
| **杂志 · 播放页** | **花信 · 播放页** | **应用内主题覆盖** |
| ![Sonata 杂志](docs/screenshots/sonata-magazine.jpg) | ![Sonata 花信](docs/screenshots/sonata-petal.jpg) | ![主题覆盖](docs/screenshots/sonata-theme-override.jpg) |

</details>

<details>
<summary>🎧 <strong>Kikoeru：本地曲库与音轨目录</strong></summary>

| 本地曲库 | 目录与音轨 |
| :---: | :---: |
| ![Kikoeru 本地曲库](docs/screenshots/kikoeru-library.jpg) | ![Kikoeru 音轨目录](docs/screenshots/kikoeru-tracks.jpg) |

</details>

<details>
<summary>🎛️ <strong><code>MENU + SELECT</code> 悬浮控制中心（跟随桌面主题与配色）</strong></summary>

| 唱机：底部抽屉 | 磁带机：顶部下拉 |
| :---: | :---: |
| ![PowerTuner 唱机](docs/screenshots/powertuner-turntable.jpg) | ![PowerTuner 磁带机](docs/screenshots/powertuner-cassette.jpg) |

</details>

### ✨ 核心特性

- **桌面与主题**：5 套布局 × 8 套全局配色自由组合，正在播放栏、卡片自定义与长按连发；三区 RGB LED 独立灯效与状态灯语。
- **影音与无线**：Sonata 本地无损 / DSD（智能歌单与拼音检索）、Kikoeru 局域网音声、Jellyfin 串流（全志 Cedar 硬件解码），以及 DAC 模式、蓝牙接收 / 手柄。
- **音频与电源**：USB DAC / 蓝牙 HD（多设备快切与电量探测）/ 扬声器自动仲裁，悬浮音效面板（`MENU + START`），主题 OSD 弹窗与安全休眠。
- **系统工具**：5 页签统一系统设置（异步 `wpa_ctrl` Wi-Fi 配网与状态弹窗），内含「开机加速」、存储清理与一键脱敏诊断报告。

<details>
<summary>🎨 <strong>桌面、主题与按键定制详情</strong></summary>

- **5 套布局**：唱机、CD 盒、磁带机、杂志、花信（各自独立版式、动画、状态栏与播放/暂停动效）。
- **8 套全局配色**：黑胶、纸本、樱夜、暮光、深海、曜石、雾蓝、苔原；与布局独立组合，全部应用共用。
- **正在播放栏**：Sonata、Kikoeru 播放时实时同步封面与转动动效；暗屏停转压暗，熄屏停止渲染。
- **桌面卡片**：6 个卡位前 5 个可放任意应用（含 `/Apps` 第三方应用），第 6 个固定「全部应用」；在「全部应用」按 `Y` 编辑。
- **快捷菜单（`MENU`）**：快速切换主题、配色、暗屏、亮度、熄屏；`FN` 拨杆 7 种动作，`F1` / `F2` 各 13 种动作。

</details>

<details>
<summary>🎵 <strong>影音应用、DAC / 蓝牙模式与音效面板详情</strong></summary>

- **Sonata**（本地音乐）：FFmpeg 进程内解码，USB DAC 直通 `S32_LE` 至 384 kHz（支持避开 352.8 kHz 开关），原生 DSD64/128/256，11 种超采样，10 段 EQ，胆味模拟（H2），同步多编码长歌词滚动，标签编辑，MTP 传歌，整轨 CUE 分轨（不含 APE / WV），本地播放统计与「智能」动态歌单、中文拼音首字母检索及 30 秒平滑睡眠渐弱。
- **Kikoeru**（对接 [kikoeru-express](https://github.com/Number178/kikoeru-express)）：6 页签浏览、弱网精准时间戳续播与离线下载队列、双语字幕、睡眠定时（含 30 秒渐弱与深度休眠）、暗夜床头模式、护卡主封面缓存。
- **Jellyfin**：Quick Connect 或账号异步登录、多服务器快切、全志 Cedar H.264/HEVC 8-bit 硬件解码（自动回退软解、NEON 4K 降采样、VSync+PLL 控帧）、服务端转码串流（含字幕烧录）、离线缓存管理、RetroArch GLSL 滤镜。
- **DAC 模式**（开发中，尚未完成真机验收）：底部 USB-C 接电脑作为 USB 声卡（44.1–384 kHz，16/24/32 位），经 EQ/胆味/Crossfeed/超采样后输出；支持「DAC + 控制」与「仅控制」免驱模式，默认采样率/位深为「自动」。使用期间底部 adb 与 USB 传歌暂停，退出后恢复；>192 kHz 时停止电平表动画防干扰；长滤波器延迟约 0.4–0.8 秒。
- **蓝牙接收**：手机经 SBC / AAC / aptX / aptX HD 推送声音到掌机并经音效处理播放，按键可反向控制（部分播放器如 YouTube Music 无曲目信息）。
- **蓝牙手柄**：无线手柄 / 键盘 / 媒体遥控，免驱（仅 Windows 实测，标准布局暂未适配）。
- **音效面板（`MENU + START`）**：Sonata 与 Kikoeru 共用，含风格（胆味 / 磁带 / 黑胶 / 12 位采样机，单选）、10 段 EQ、耳机 Crossfeed、超采样与 IR 卷积（WAV 放入 `System/bricktodap/ir/`，最长约 1.5s，DSD 与 >192 kHz 自动旁路）。

</details>

<details>
<summary>⚙️ <strong>音频路由、电源休眠、主题 OSD、开机加速与安全启动详情</strong></summary>

- **音频路由**：USB DAC > 蓝牙 > 机身扬声器自动仲裁，支持悬浮控制中心手动覆盖；USB DAC 音量同步与拔出自动暂停。
- **蓝牙 HD**：bluealsa 支持 LDAC / aptX HD / AAC / SBC-XQ，AVRCP 音量接管与断连自动暂停。
- **闲置休眠**：默认 5 分钟暗屏、再 10 分钟深度休眠（时长可改含永不，可交还原厂）；播放和传输期间不休眠。
- **主题 OSD 弹窗**：音量、亮度、充电、低电量、外设插拔与 Wi-Fi 状态均由 `brick_osd` 按当前主题绘制，替代原厂 `trimui_osdd`（创建空文件 `System/bricktodap/use_stock_osd` 可切回原厂）。
- **开机加速**（系统设置 → 高级与维护）：可逐项关闭冗余原厂开机服务（`fontconfig`、`avahi`、`dnsmasq`、`stock_mtp`、`adbd`）、修复 `wpa_supplicant` 启动空等 bug、以及仅在 BrickToDAP 模式下跳过 `musicserver` / `trimui_btmanager` / `trimui_scened`；原件备份在 `/usr/trimui/bootboost_orig/` 并带 SHA256 校验，随时一键复原。
- **电源键与安全启动**：短按安全息屏（不断音乐与下载），长按 1.5s 关机确认；开机按住 `L2 + R2` 临时进原厂，桌面连续崩溃 2 次或 SD 卡缺失文件时自动回退原厂。

</details>

### 📦 安装（原版系统覆盖包）

适用 TrimUI Brick 原厂系统（`1.1.0` 与 `1.1.1` 已真机验证；`1.1.1` 使用 v0.2.0 验证）。

1. 从 [Releases](../../releases) 下载 `BrickToDAP_v0.2.0_StockOverlay.zip`（可用同名 `.sha256` 校验）。
2. 解压到 **TF 卡根目录**（直接得到 `System/`、`Apps/`、`README_BrickToDAP.txt`，勿多套一层目录）。
3. 插卡开机，在原厂「应用」中运行 **「安装 BrickToDAP」**（成功约 2 秒后自动重启进入；失败原因见 `System/bricktodap/install.log`）。
4. 进入「系统设置」连接 Wi-Fi，按下方配置表设置各应用。

**回到原厂界面**：开机按住 `L2 + R2`（临时一次）；或桌面「全部应用」→ **「恢复原厂桌面」** 并重启（会同步复原「开机加速」改动）。

<details>
<summary>🔄 <strong>升级注意事项与安装器行为说明</strong></summary>

- **覆盖升级**：直接解压覆盖即可，不会覆盖 `MainUI.stock`；主题、卡片与应用配置均保留。
- 从 v0.1.6 或更早版本升级：建议重新运行一次「安装 BrickToDAP」，以更新 `/usr/trimui/bin/MainUI` 启动包装脚本（获得关机/重启前优雅停进程与干净卸载 SD 卡保护）；安装时屏幕会显示步骤清单并提前校验备份。
- 从 v0.1.5 升级：若改过 DAC 模式设置，请在菜单中改回「自动」；用过蓝牙手柄请在电脑端取消配对后重配。
- 想重置 Sonata 默认键位或主题配置：删除 `buttons.ini` 或 `themes.ini` 后重开。
- **安装器做了什么**：备份 `/usr/trimui/bin/MainUI` 为 `MainUI.stock` 并写入启动包装脚本；停用冲突旧自启脚本（`ledmode / cpumax / btaudio / usbaudio / tailscale_boot.sh` 改名为 `.disabled`，恢复原厂时改回）；所有运行时 `.pid` / `.ctl` / 状态文件仅写 `/tmp`，不写 FAT32 卡。

</details>

### 🎚️ 应用配置与使用

| 应用 / 功能 | 需要准备的内容 |
| :--- | :--- |
| **Sonata** | 音乐放进 TF 卡 `/Music/` 或用「USB 传歌」拷入；同名 `.lrc` 歌词；配置在 `Apps/SonataBrick/buttons.ini`。 |
| **Sonata「下载」页**（可选） | 自备 `aarch64` 版 `yt-dlp`、`qjs` 与带 MP3 编码器的静态 `ffmpeg` 放入 `Apps/SonataBrick/bin/`（不附带）。 |
| **Kikoeru** | 复制 `Apps/Kikoeru/config.ini.example` 为 `config.ini`，填写 `server` / `username` / `password`。 |
| **Jellyfin** | 复制 `Apps/Jellyfin/config.ini.example` 为 `config.ini`，填写服务器地址；可 `A` 用 Quick Connect 登录。自定义滤镜放 `Apps/Jellyfin/shaders/`。 |
| **Tailscale**（可选） | 「系统设置 → Tailscale」启动并扫码登录；Headscale / 预授权密钥见 `System/bricktodap/daemons/tailscale/config.ini`。 |
| **蓝牙** | 在「系统设置 → 蓝牙」配对；编码与策略可在该页或悬浮控制中心切换。 |

> ⚠️ Kikoeru 与 Jellyfin 使用明文 HTTP，配置密码与 Tailscale 密钥以明文存在 TF 卡上；请仅在可信局域网或隧道内使用，转让前请删除。

<details>
<summary>🎮 <strong>全局与桌面按键速查</strong></summary>

| 场景 | 按键 | 功能 |
| :--- | :--- | :--- |
| **全局** | `MENU + SELECT` | 悬浮控制中心（方向键 / `L2 / R2` / `A` 子菜单 / `B` 关闭）；保留原厂 OSD 时不响应 |
| **Sonata / Kikoeru** | `MENU + START` | 悬浮音效面板（`L1 / R1` 切页，左右调，`L2 / R2` 快切，`Y` 旁路，`START` 重载，`B` 关闭） |
| **电源 / 快捷** | 电源短按 / 长按 1.5s | 安全息屏（不断音乐） / 关机确认；`FN`、`F1`、`F2` 可自定义（`F1` 默认调亮度） |
| **桌面** | 方向键 / `A` / `X` / `MENU` | 选卡 / 打开 / 系统设置 / 快捷菜单 |
| **全部应用** | `A` / `Y` / `B` | 启动 / 编辑桌面卡片 / 关闭 |
| **卡片编辑器** | 上下 / `A` 或右 / `L1 / R1` | 选卡位 / 更换应用 / 翻页 |
| **开机** | 按住 `L2 + R2` | 临时进入原厂界面 |

</details>

### 🔧 排错

<details>
<summary><strong>原厂「应用」里没有「安装 BrickToDAP」，卡上其他内容也不显示</strong></summary>

多半因 SD 卡残留旧 **GPT 分区表头** 导致未被挂载。SSH 确认：`grep SDCARD /proc/mounts`（为空）、`grep mmcblk1 /proc/partitions`（无 `mmcblk1p1`）、`dmesg | grep GPT`。

- **修法一（会清空卡）**：管理员命令行 `diskpart` → `list disk` → `select disk N`（确认是 SD 卡）→ `clean` → `create partition primary` → 格式化 FAT32（>32 GB 用 guiformat / Rufus）。
- **修法二（SSH 清残留 GPT，不动文件）**：仅适用 MBR 分区从第 2048 扇区开始的卡，先备份再清第 1–33 扇区：

```sh
dd if=/dev/mmcblk1 of=/tmp/sd_head.bin bs=512 count=2048   # 备份卡头 1 MB 并拷回电脑
dd if=/dev/zero of=/dev/mmcblk1 bs=512 seek=1 count=33 conv=fsync
reboot
```

</details>

<details>
<summary><strong>卡上其他内容正常，只是没有「安装 BrickToDAP」</strong></summary>

检查是否解压到了 TF 卡**根目录**（Windows「全部解压」会多套一层目录）；正确结果应直接看到 `Apps/BrickToDAPSetup/`。

</details>

<details>
<summary><strong>安装器亮红灯 / 装完未进入 BrickToDAP</strong></summary>

查看卡上 `System/bricktodap/install.log` 中的失败原因与固件版本；开机按住 `L2 + R2` 会按设计进入原厂。

</details>

### 🛠️ 开发者：SSH、源码编译与目录结构

<details>
<summary><strong>🔑 SSH 远程访问与调试工具</strong></summary>

| 固件 | SSH | 说明 |
| :--- | :--- | :--- |
| `1.1.1` | 原厂自带 OpenSSH | 端口 `22`，`root`，出厂密码 `tina`（建议立即 `passwd` 修改）；支持 SFTP |
| `1.1.0` | 无 | 需另装 [BrickTools](https://github.com/hugorosario/BrickTools) 开启 Dropbear（无 SFTP） |

`scripts/brickdbg.py` 从环境变量 `BRICK_HOST` / `BRICK_PASS` 或用户目录 `.brickdbg_host` / `.brickdbg` 读取地址与密码，切勿写入仓库。

</details>

<details>
<summary><strong>🐳 从源码编译、打包与仓库目录</strong></summary>

使用 `ghcr.io/loveretro/tg5040-toolchain:latest`（产物须 `<= GLIBC_2.27`，桌面/设置/守护进程零 `libasound`，脚本须无 BOM UTF-8 + LF）：

```bash
docker run --rm -v "$PWD:/work" \
  -e BUILD_TARGET="libs apps daemons check-headers host-tests verify-glibc package-bundle" \
  ghcr.io/loveretro/tg5040-toolchain:latest bash /work/build/docker-build.sh
```

- 首次编译会下载静态依赖到 `build/deps/`；产物输出到 `out/dist/BrickToDAP_v<VERSION>_StockOverlay.zip`。
- 两份大体积外部二进制不入库（缺失仅警告）：静态 arm64 `ffmpeg` → `build/assets/kikoeru/ffmpeg`（或 `KIKOERU_FFMPEG`）；官方静态 arm64 `tailscale` / `tailscaled` → `daemons/tailscale/pkg/bin/`。

| 目录 | 内容 |
| :--- | :--- |
| `libs/` | `brick_platform` / `brick_ui` / `brick_audio` / `brick_ipc` 静态库 |
| `apps/` | `bricktodap`、`settings_ui`、`sonata`、`kikoeru`、`jellyfin`、`dac`、`gamepad` |
| `kernel/` | DAC 模式 USB 声卡与按键内核模块 |
| `daemons/` | `usbaudio`、`btaudio`、`powertuner`、`tailscale` |
| `shared/` | 字体、根证书、主题、启动/安装脚本、`overlay/` 安装器 |
| `build/` / `scripts/` / `tests/` / `LICENSES/` | 构建打包、远程调试、宿主机 C99 单测、许可证全文 |

</details>

### ⚠️ 已知问题（v0.2.0）

- **USB 传歌安全退出**：写入先缓冲在内存中，请先在掌机关闭「USB 传歌」再拔线、取卡或关机，避免文件损坏。
- **Wi-Fi 7 / WPA3 兼容性**：板载 XR829 仅支持 2.4GHz 802.11b/g/n 与 WPA2-PSK，不支持纯 WPA3（SAE）或强制 PMF；部分 Wi-Fi 7 路由器 2.4G 混合热点在 HT40 / TWT / U-APSD 下可能卡顿断连。建议设为 **20MHz 频宽、关闭强制 PMF 与 2.4G Wi-Fi 7 / TWT**，或使用专用 2.4G IoT SSID。
- **部分新功能尚未完成充分真机验收**：详见下方完整清单。

<details>
<summary><strong>展开全部已知问题</strong></summary>

- 覆盖包不自带 SSH（1.1.1 原厂自带，1.1.0 需 BrickTools）。
- 残留旧 GPT 表头的 SD 卡不被原厂系统挂载（见「排错」）。
- 音频独占抢占同步阶梯在极端失败路径下最坏约 `1.66 s`/对端（保留 `EBUSY` 独占语义）。
- `bluetoothd` AVRCP 绝对音量补丁按特征字节匹配（1.1.1 固件不含 GNU Build-ID）。
- 下载队列失败记录最多保留 16 条（留最早的）；Jellyfin 队列不记录服务器地址，换服前请先清空。
- Jellyfin 目前仅跟随全局配色，尚无布局主题。
- Sonata 输出 ≥352.8 kHz 24/32-bit PCM 至 USB DAC 时，动画期间可能轻微断流/咔哒声，建议开启「避开 352.8 kHz」或改用 DSD / ×4 及以下倍率（详见 [`apps/sonata/CHANGELOG.md`](apps/sonata/CHANGELOG.md)）。
- DSD256 + SoXR：开播头几秒有少量断音计数，仅单台 USB DAC 测过。
- 蓝牙音量记忆与电量探测仅以少量耳机测过；第二副耳机快切、软件音量模式及更多品牌耳机仍待补充实测。
- DAC 控制模式下 `F1` 默认为亮度键，需先在「系统设置」改键后才会发给电脑。
- **未充分实测**：新版安装器屏幕进度画面、Jellyfin / Sonata 下载、蓝牙接收多播放器与反向控制、手柄重配摇杆扳机、DAC `F1` / `F2` 与 IR 卷积、Kikoeru 新风格与 IR 卷积、其他型号 USB DAC。

</details>

### 📝 版本记录

完整变更说明见 [`CHANGELOG.md`](CHANGELOG.md)。

- **v0.2.0**（2026-12-31）：新增 Jellyfin 全志 Cedar H.264/HEVC 8-bit 硬件解码（VSync+PLL 控帧、NEON 4K 降采样、自动回退软解）、5 页签系统设置重整、三区 RGB LED 状态灯语、Sonata 智能歌单/拼音检索/异步长歌词滚动、存储清理与脱敏诊断报告、安装器步骤进度画面、蓝牙快切/退避重连/电量探测、暂停/切歌淡入淡出；完成两轮全库可靠性审计修复与实机护电 ≥60%/息屏/蓝牙/USB DAC 验收。

<details>
<summary><strong>查看历史版本记录（v0.1.0 – v0.1.6）</strong></summary>

- **v0.1.6**（2026-12-26）：新增 Sonata 整轨 CUE 分轨、下载队列重启续传、DAC 断连提示与 `F1`/`F2` 控制支持；DAC 采样率/位深默认「自动」；修复蓝牙接收标题截断/多播放器缺信息、手柄摇杆/扳机范围、Kikoeru 退出误删半成品、Sonata 单声道电平表不动；USB 传歌提速至约 13 MB/s，自适应降频下调频点。

- **v0.1.5**（2026-12-25）：新增音效面板风格页、IR 卷积、Crossfeed、DAC 模式、蓝牙接收/手柄、启动/退出过渡动画、充电上限、自适应降频、曲库排序、自动封面与蓝牙分设备音量记忆；`MENU + START` 改为音效面板，`MENU + SELECT` 为控制中心；修复内置声卡 44.1k 快 8%、蓝牙突跳音量、EQ 预设名滞后、Jellyfin 切分辨率闪退、SoXR DSD 丢数据、长歌词换行等；大幅优化超采样/DSD 计算。
- **v0.1.4**（2026-12-21）：重构磁带透明水晶壳主题与 CD 盒透视翻盖；同步唱机/CD 桌面焦点动画；修复 `BuMenu` 首帧闪烁、`F1`/`F2` 分发、杂志遮罩与 Jellyfin 电源菜单预设读取。
- **v0.1.3**（2026-12-20）：原子写入防止断电/满卡丢数据，升级保留主题与 Sonata 配置；修复 Tailscale 自启无法关闭与 EQ 状态偶发读错；随包附带许可证文本。
- **v0.1.2**（2026-12-20）：接管闲置暗屏与深度休眠、主题化系统弹窗、启用 `F1`/`F2`、新增胆味（H2）与 CD 立体声频谱。
- **v0.1.1**（2026-12-19）：修复 Kikoeru 续播偶发解码失败与忙时空转；设置弹窗改为毛玻璃背景。
- **v0.1.0**（2026-12-19）：首个整合版本，5 套布局 × 8 套配色、自定义卡片与一键安装/恢复覆盖包。

</details>

### 🙏 致谢与许可

**BrickToDAP © 2026 [Shizzle904](https://github.com/Shizzle904)**（派生代码版权归原作者）。仓库无单一许可证：Sonata / Kikoeru / Jellyfin / PowerTuner 为 **GPL-3.0**，UsbAudio / Tailscale 组件为 **CC BY-NC-SA 4.0**（非商业），详见 [`LICENSE.md`](LICENSE.md) 与 [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)。

<details>
<summary><strong>查看开源组件与致谢列表</strong></summary>

- Sonata 派生自 Ponjen 的 [Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick)；胆味模拟移植自 Glow H2 1.3（GPL-3.0）。
- [FFmpeg](https://ffmpeg.org/)、[libsoxr](https://sourceforge.net/projects/soxr/)、[r8brain-free-src](https://github.com/avaneev/r8brain-free-src)、[PFFFT](https://bitbucket.org/jpommier/pffft)、[libbs2b](https://bs2b.sourceforge.net/)、[bluez-alsa](https://github.com/arkq/bluez-alsa)、[Tailscale](https://tailscale.com/)、[cJSON](https://github.com/DaveGamble/cJSON)、[SDL2](https://www.libsdl.org/)、[stb_image](https://github.com/nothings/stb)、[libretro/glsl-shaders](https://github.com/libretro/glsl-shaders)、[kikoeru-express](https://github.com/Number178/kikoeru-express)、[LoveRetro/tg5040-toolchain](https://github.com/LoveRetro/tg5040-toolchain)、[hugorosario/BrickTools](https://github.com/hugorosario/BrickTools)。

</details>

---

<a id="english"></a>

## English

BrickToDAP installs as a **stock OS overlay**: no flashing, no repartitioning, and the stock UI is always one step away. Screenshots are in the Chinese section above (all covers, titles and lyrics shown are generated demo content).

- **Desktop `bricktodap`**: app launcher, now-playing bar, quick menu, Wi-Fi and USB music transfer.
- **Three media apps**: Sonata (local lossless / DSD), Kikoeru (LAN voice works) and Jellyfin (streaming & offline cache).
- **Settings & tools**: unified Settings (async `wpa_ctrl` Wi-Fi with themed pop-ups), including **Boot Boost**, storage cleanup and a redacted diagnostics report.
- **Four resident services**: `usbaudio`, `btaudio`, `powertuner` (themed OSD & overlay panel) and `tailscale` (optional).

> This monorepo merges the formerly separate SonataBrick, KikoeruBrick, JellyfinBrick, UsbAudioBrick, BtAudioBrick, PowerTunerBrick and TailscaleBrick projects. **Only the integrated overlay is released**; `build/build_standalone.sh` is unverified and the old standalone repos are frozen.

### ✨ Features

- **Desktop & themes**: 5 layouts × 8 global palettes, spinning now-playing bar, 5 editable home cards, hold-repeat navigation, 3-zone RGB LED effects & status language.
- **Media & wireless**: Sonata lossless/DSD (smart playlists & pinyin search), Kikoeru LAN client, Jellyfin streaming (Allwinner Cedar HW decode), plus DAC mode, BT receiver and BT gamepad.
- **Audio & power**: auto routing (USB DAC > BT quick-switch & battery probe > speaker), sound panel (`MENU + START`), themed OSD pop-ups, idle dimming/deep sleep.
- **System tools**: 5-tab unified Settings (async `wpa_ctrl` Wi-Fi with themed pop-ups), reversible **Boot Boost**, storage cleanup and a redacted diagnostics report.

<details>
<summary>🎨 <strong>Desktop, themes & media app details</strong></summary>

- **Sonata**: in-process FFmpeg decoding, USB DAC passthrough up to 384 kHz `S32_LE`, native DSD64/128/256, 11 oversampling algorithms, 10-band EQ, tube (H2) stage, synced lyrics, tag editor, MTP transfer, CUE sheets (not APE/WV).
- **Kikoeru** ([kikoeru-express](https://github.com/Number178/kikoeru-express)): browsing, resumable offline downloads, bilingual subtitles, sleep timer (incl. deep sleep), night mode.
- **Jellyfin**: Quick Connect or password login, transcoded streaming with burned-in subtitles, offline cache, RetroArch GLSL filters.
- **DAC mode** (in development, not yet hardware-accepted): bottom USB-C becomes a USB sound card (44.1–384 kHz, 16/24/32-bit) through EQ/tube/crossfeed/oversampling; includes "DAC + control" and "Control only" driver-free modes, defaulting to "Auto" rate/depth (adb/MTP paused while active; long filters add 0.4–0.8 s delay).
- **Bluetooth receiver / gamepad**: phone playback through SBC/AAC/aptX/aptX HD with track controls; wireless gamepad/keyboard/media remote (Windows-tested only; non-standard controller layout).
- **Sound panel (`MENU + START`)**: one style at a time (tube/tape/vinyl/12-bit sampler), EQ, crossfeed, oversampling, IR convolver (`System/bricktodap/ir/`, up to ~1.5 s WAV; bypassed for DSD and >192 kHz).
- **Boot Boost** (Settings → Advanced): toggle unused stock services (`fontconfig`, `avahi`, `dnsmasq`, `stock_mtp`, `adbd`), fix the `wpa_supplicant` 5×500 ms boot wait bug, and skip `musicserver`/`trimui_btmanager`/`trimui_scened` under BrickToDAP only; SHA256-verified backups in `/usr/trimui/bootboost_orig/`, auto-restored with Stock UI.

</details>

### 📦 Installation (stock OS overlay)

Verified on TrimUI Brick stock firmware `1.1.0` and `1.1.1` (the latter with v0.2.0).

1. Download `BrickToDAP_v0.2.0_StockOverlay.zip` from [Releases](../../releases) (verify with `.sha256`).
2. Extract to the **SD card root** (`System/`, `Apps/`, `README_BrickToDAP.txt` — no extra wrapper folder).
3. Boot the stock UI and run **"Install BrickToDAP"** from Apps (reboots automatically on success; check `System/bricktodap/install.log` on failure).
4. Join Wi-Fi in Settings and configure the apps below.

**Back to stock UI**: hold `L2 + R2` at power-on (one boot), or run All Apps → **"Restore Stock UI"** and reboot (also restores Boot Boost changes).

<details>
<summary>🔄 <strong>Upgrading notes</strong></summary>

Extract the new overlay on top to keep themes, home cards and configs. From v0.1.6 or earlier, re-run "Install BrickToDAP" once to update the `/usr/trimui/bin/MainUI` boot wrapper (clean shutdown & SD unmount guard); the installer now displays step progress on screen. From v0.1.5: set DAC mode rate/depth back to "Auto" if previously changed, and re-pair the Bluetooth gamepad on your computer.

</details>

### 🎚️ Setting up the apps

| App / feature | What you provide |
| :--- | :--- |
| **Sonata** | Put music in `/Music/` on the card (or copy via USB transfer); `.lrc` lyrics; config in `Apps/SonataBrick/buttons.ini`. |
| **Sonata Download tab** (optional) | `aarch64` `yt-dlp`, `qjs` and static `ffmpeg` with MP3 encoder in `Apps/SonataBrick/bin/` (not shipped). |
| **Kikoeru** | Copy `Apps/Kikoeru/config.ini.example` to `config.ini`; set `server`, `username`, `password`. |
| **Jellyfin** | Copy `Apps/Jellyfin/config.ini.example` to `config.ini`; set server (or use Quick Connect via `A`). Filters go in `Apps/Jellyfin/shaders/`. |
| **Tailscale** (optional) | Start and scan QR in Settings; Headscale / pre-auth key in `System/bricktodap/daemons/tailscale/config.ini`. |
| **Bluetooth** | Pair in Settings; switch codec/policy there or in the control center. |

> ⚠️ Kikoeru and Jellyfin use plain HTTP and store credentials/Tailscale keys in plain text on the SD card. Use on a trusted LAN or tunnel only.

### 🔧 Troubleshooting

<details>
<summary><strong>Missing installer & SD card files / red LED</strong></summary>

- **Nothing from the card shows**: likely a stale GPT header blocking mount. Run `diskpart` → `list disk` → `select disk N` → `clean` → `create partition primary` → format FAT32 (erases card). See the Chinese section for an SSH file-preserving fix.
- **Other files show, installer missing**: extract directly to the SD card root so `Apps/BrickToDAPSetup/` sits at top level.
- **Red LED / did not enter BrickToDAP**: check `System/bricktodap/install.log`.

</details>

### 🛠️ Developers: SSH & Building

<details>
<summary><strong>SSH access & Docker build command</strong></summary>

- **Firmware `1.1.1`**: ships OpenSSH (port `22`, `root`, factory password `tina` — change via `passwd`). **Firmware `1.1.0`**: needs BrickTools.
- `scripts/brickdbg.py` reads `BRICK_HOST` / `BRICK_PASS` or `~/.brickdbg_host` / `~/.brickdbg`.

```bash
docker run --rm -v "$PWD:/work" \
  -e BUILD_TARGET="libs apps daemons check-headers host-tests verify-glibc package-bundle" \
  ghcr.io/loveretro/tg5040-toolchain:latest bash /work/build/docker-build.sh
```

Two large untracked binaries are optional (warned if missing): static arm64 `ffmpeg` at `build/assets/kikoeru/ffmpeg` (or `KIKOERU_FFMPEG`), and static arm64 `tailscale` / `tailscaled` in `daemons/tailscale/pkg/bin/`.

</details>

### ⚠️ Known issues (v0.2.0)

- **USB music transfer**: writes buffer in memory — turn USB transfer off on the handheld before unplugging or powering off.
- **Wi-Fi 7 / WPA3 compatibility**: the XR829 radio supports 2.4GHz 802.11b/g/n and WPA2-PSK only (no pure WPA3/SAE or required PMF). Some Wi-Fi 7 routers on a 2.4GHz mixed SSID with HT40 / TWT / U-APSD can trigger TX queue stalls or drops; set 2.4GHz to **20MHz, disable required PMF and 2.4GHz Wi-Fi 7/TWT**, or use a dedicated 2.4GHz IoT SSID.

<details>
<summary><strong>Show all known issues</strong></summary>

- Stale GPT headers prevent mounting by stock OS.
- Exclusive audio preemption retry ladder takes up to ~1.66 s per peer in worst-case failure paths (intentional `EBUSY` exclusivity design).
- The `bluetoothd` AVRCP absolute-volume patch matches firmware bytes (the 1.1.1 binary has no GNU Build-ID).
- Download queues keep at most 16 failed entries (oldest kept); Jellyfin's queue does not store the server address.
- Jellyfin follows the global palette only (no layout themes yet).
- Sonata ≥352.8 kHz 24/32-bit PCM to USB DAC may produce small dropouts while animating (enable "Avoid 352.8 kHz" or use DSD / ≤×4).
- DSD256 + SoXR: a few dropouts counted in the first seconds (single DAC tested).
- BT volume memory & battery probing tested with limited headphones; multi-headphone switching and software volume mode need more testing. DAC control mode keeps `F1` mapped to brightness by default.
- **Not fully hardware-tested**: new installer screen UI, Jellyfin/Sonata downloads, multi-player BT receiver & remote control, gamepad sticks/triggers after re-pairing, DAC `F1`/`F2` & IR convolver, new Kikoeru styles/convolver, other USB DACs.

</details>

### 📝 Changelog

Full notes: [`CHANGELOG.md`](CHANGELOG.md).

- **v0.2.0** (2026-12-31): Allwinner Cedar H.264/HEVC 8-bit HW decode in Jellyfin (VSync+PLL pacing, NEON 4K downscale, automatic SW fallback), 5-tab Settings overhaul, 3-zone RGB LED status language, Sonata smart playlists/pinyin search/async lyrics scroll, storage cleanup & redacted diagnostics report, installer step-progress UI, BT quick-switch/backoff/battery probing, fade-in/out; two rounds of reliability audit fixes and on-device charge-limit (≥60%)/screen-off/BT/USB DAC verification.

<details>
<summary><strong>Show earlier releases (v0.1.0 – v0.1.6)</strong></summary>

- **v0.1.6** (2026-12-26): CUE sheets in Sonata; resumable download queues; DAC disconnect alerts & `F1`/`F2` control (default "Auto" rate/depth); BT receiver title/multi-player fixes, gamepad range fix, Kikoeru partial-file fix, Sonata mono meter fix; ~13 MB/s USB transfer and tuned adaptive clocks.

- **v0.1.5** (2026-12-25): style page, IR convolver, crossfeed, DAC mode, BT receiver & gamepad, launch/exit transitions, charge limit, adaptive clocking, library sorting, generated covers, per-headphone BT volume memory; `MENU + START` sound panel, `MENU + SELECT` control center; 44.1k rate/BT jump/EQ/Jellyfin/DSD/lyric-wrap fixes and DSP speedups.
- **v0.1.4** (2026-12-21): transparent crystal Cassette redesign, Jewel CD flip lid, synced focus transitions, `BuMenu`/hotkey/scrim fixes.
- **v0.1.3** (2026-12-20): atomic writes, upgrade preservation, Tailscale autostart & EQ fixes, bundled licenses.
- **v0.1.2** (2026-12-20): idle dim/deep sleep, themed OSD pop-ups, `F1`/`F2`, tube (H2) stage, stereo CD spectrum.
- **v0.1.1** (2026-12-19): Kikoeru decode/busy fixes, frosted-glass settings popups.
- **v0.1.0** (2026-12-19): first integrated release.

</details>

### 🙏 Credits and licenses

**BrickToDAP © 2026 [Shizzle904](https://github.com/Shizzle904)**; derived code remains the copyright of its authors. No single license: Sonata, Kikoeru, Jellyfin and PowerTuner are **GPL-3.0**; UsbAudio and Tailscale components are **CC BY-NC-SA 4.0** (non-commercial). See [`LICENSE.md`](LICENSE.md) and [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md). Sonata is a fork of [Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick) by Ponjen; the tube stage is ported from Glow H2 1.3.
