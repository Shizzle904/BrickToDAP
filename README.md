<h1 align="center">BrickToDAP</h1>

<p align="center">
  把 <strong>TrimUI Brick (<code>TG3040</code> / Allwinner A133P / Stock OS)</strong> 变成一台纯粹的 Hi-Fi 数字音乐播放器（DAP）的桌面与影音系统<br/>
  A desktop shell and media stack that turns the <strong>TrimUI Brick</strong> into a dedicated Hi-Fi digital audio player
</p>

<p align="center">
  <img alt="version" src="https://img.shields.io/badge/version-v0.1.6-ff8a65" />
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

BrickToDAP 以「原版系统覆盖包」的形式安装：不刷机、不改分区，只在开机时用自己的桌面替换原厂启动界面，原厂界面随时可以找回。覆盖包内含：

- **桌面 `bricktodap`**：开机即进入的音乐播放器桌面，负责应用启动、正在播放栏、快捷菜单、Wi-Fi 与 USB 传歌。
- **三个影音应用**：Sonata（本地无损 / DSD）、Kikoeru（局域网音声）、Jellyfin（串流与离线影库）。
- **统一系统设置**：系统、Tailscale、均衡器、蓝牙、电源集中在一个应用里。
- **四个常驻服务**：USB 音频（`usbaudio`）、蓝牙音频（`btaudio`）、功耗调校与悬浮控制中心（`powertuner`）、Tailscale（可选）。

> 本仓库把原先独立开发的 SonataBrick、KikoeruBrick、JellyfinBrick、UsbAudioBrick、BtAudioBrick、PowerTunerBrick、TailscaleBrick 合并为一个 Monorepo，共用平台、界面、音频与进程通信四个静态库。
>
> **独立 APP 打包未验证**：目前只发布整合的覆盖包。`build/build_standalone.sh` 未经验证，后台服务的独立启动脚本已移除，单独打包或安装某个应用、服务不作保证。旧的独立仓库已停止更新，其中保留的历史 release 不会再同步新功能和修复。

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

#### 1. 桌面与主题

- **5 套布局**：唱机、CD 盒、磁带机、杂志、花信。每套都有自己的版式、操作动画、状态栏和播放 / 暂停动效。
- **8 套全局配色**：黑胶、纸本、樱夜、暮光、深海、曜石、雾蓝、苔原。配色与布局独立，任意组合；所有应用共用同一份配色。
- **正在播放栏**：Sonata、Kikoeru 播放时把封面传给桌面，显示成转动的唱片或 CD。暗屏时停转并整体压暗，熄屏时不渲染。
- **自定义桌面卡片**：6 个卡位中前 5 个可以放任意应用（含 `/Apps` 里的第三方应用），第 6 个固定为「全部应用」。在「全部应用」里按 `Y` 打开编辑器。
- **快捷菜单（`MENU`）**：切主题、配色、暗屏、亮度、熄屏。
- **实体键自定义**：`FN` 拨杆有 7 种动作，`F1` / `F2` 各有 13 种动作。

#### 2. 影音应用

- **Sonata**（本地音乐）：FFmpeg 进程内解码，USB DAC 直通 `S32_LE` 至 384 kHz，原生 DSD64 / 128 / 256，SoC 实时超采样（11 种算法），10 段 EQ，胆味模拟（电子管 H2），同步歌词，标签编辑，USB 传歌（MTP），整轨 CUE 分轨（FLAC / WAV 等可播放的格式，不含 APE / WV）。
- **Kikoeru**（局域网音声，对接 [kikoeru-express](https://github.com/Number178/kikoeru-express)）：6 个页签浏览、离线下载（重启后自动继续）与断点续播、双语字幕、睡眠定时、暗夜床头模式。
- **Jellyfin**：Quick Connect 或账号登录、服务端转码串流（含字幕烧录）、离线缓存、RetroArch GLSL 画面滤镜。
- **DAC 模式**（开发中，尚未完成真机验收）：用底部 USB-C 接口连接电脑，掌机就是一块 USB 声卡（44.1–384 kHz，16 / 24 / 32 位）；声音经过均衡器、电子管、Crossfeed 和超采样后，从扬声器、耳机或顶部接口的 USB DAC 播放。使用期间底部接口的 adb 与 USB 传歌不可用，退出后恢复。开启长滤波器超采样会带来约 0.4–0.8 秒延迟，看视频时请关闭。另有「DAC + 控制」和「仅控制」模式：掌机按键当作电脑的媒体键或键盘，电脑无需装驱动。采样率和位深默认「自动」，由电脑选择；也可以在菜单里固定。输入或顶部接口的 USB DAC 高于 192 kHz 时，电平表换成提醒文字，画面静止，以免干扰声音。
- **蓝牙接收**：手机经蓝牙把声音送到掌机，经音效处理后播放，按键可控制播放和切歌；退出后恢复为连接耳机。支持 SBC / AAC / aptX / aptX HD。部分播放器（如 YouTube Music）取不到曲目信息。
- **蓝牙手柄**：掌机当作电脑等设备的无线手柄、键盘或媒体遥控，免驱动。目前只在 Windows 上实测过；标准手柄布局还没有适配，部分网页或游戏里的摇杆轴显示会不一样。
- **系统设置**：Wi-Fi（软键盘配网）、蓝牙、系统级 10 段 EQ、Tailscale、电源与 `FN` / `F1` / `F2` 键位。

#### 3. 音频、电源与稳定性

- **音效面板（`MENU + START`）**：Sonata 与 Kikoeru 共用同一套布局，Kikoeru 可以单独覆盖某一项。
  - 风格：胆味、磁带、黑胶、12 位采样机，一次开一种，强度可调。
  - 10 段 EQ、耳机 Crossfeed、超采样。
  - IR 卷积：用于耳机校正或空间声。把 WAV（16 / 24 / 32 位整数或 32 位浮点，最长约 1.5 秒）放进 `System/bricktodap/ir/`，在面板里选择。DSD 直通和高于 192 kHz 的声音不处理。
- **音频路由自动仲裁**：USB DAC > 蓝牙 > 机身扬声器，可在悬浮控制中心手动覆盖；USB DAC 音量同步、线控按键、拔出自动暂停。
- **蓝牙 HD**：bluealsa，支持 LDAC / aptX HD / AAC / SBC-XQ，AVRCP 音量接管，耳机断开自动暂停。
- **闲置休眠**：默认 5 分钟无操作暗屏，再过 10 分钟深度休眠；时长可改（含永不），也可关掉接管、交还原厂。播放和传输中不会休眠。
- **系统弹窗**：音量、亮度、充电和低电量提示按当前主题绘制，替代原厂 `trimui_osdd`；在卡上建立空文件 `System/bricktodap/use_stock_osd` 可保留原厂的。
- **电源键**：短按安全息屏，音乐与下载不中断；长按 1.5 秒弹出关机确认。
- **安全启动**：开机按住 `L2 + R2` 进入原厂界面；桌面连续崩溃 2 次自动回退原厂界面；SD 卡上缺少 BrickToDAP 时同样直接进入原厂界面。

### 📦 安装（原版系统覆盖包）

适用：TrimUI Brick 原厂系统。固件 `1.1.0` 和 `1.1.1` 都已在真机上验证安装与恢复（`1.1.1` 用的是 v0.1.5 安装包）。

1. **下载**：在 [Releases](../../releases) 页下载 `BrickToDAP_v0.1.6_StockOverlay.zip`，可用同名 `.sha256` 校验。
2. **解压到 TF 卡根目录**：得到 `System/`、`Apps/` 和 `README_BrickToDAP.txt`，与卡上已有文件夹合并。
3. **运行安装器**：插卡开机，在原厂界面「应用」中运行 **「安装 BrickToDAP」**。
   - 指示灯琥珀色 = 正在安装；绿色 = 成功，约 2 秒后自动重启进入 BrickToDAP；
   - 红色 = 失败，留在原厂界面，原因见 `System/bricktodap/install.log`。
4. **首次设置**：在「系统设置」连接 Wi-Fi，按下一节配置应用。

**回到原厂界面**

- 临时一次：开机时按住 `L2 + R2`。
- 彻底恢复：桌面「全部应用」→ **「恢复原厂桌面」**，重启后即为原厂界面；BrickToDAP 文件仍留在卡上，可随时重新安装。

**升级**：把新版覆盖包解压覆盖即可（安装器可重复运行，不会覆盖已备份的原厂 `MainUI.stock`）。桌面主题、卡片、各应用设置与服务器配置保留。从 v0.1.1 或更早版本升级时，请再运行一次「安装 BrickToDAP」（开机启动脚本有更新）。从 v0.1.5 升级时，如果改过 DAC 模式的设置，请在它的菜单里把采样率和位深改成「自动」；用过蓝牙手柄的，请在电脑上删除配对后重新配对。想取回 Sonata 的默认键位或主题配置，删掉 `buttons.ini` 或 `themes.ini` 再打开 Sonata。

<details>
<summary>🔍 <strong>安装器做了什么</strong></summary>

- 备份原厂 `/usr/trimui/bin/MainUI` 为 `MainUI.stock`（已存在则跳过），换成一个启动包装脚本。
- 包装脚本在开机时检查 `L2 + R2`、崩溃计数与 SD 卡文件，然后拉起 Wi-Fi、常驻服务和桌面。
- 停用与常驻服务冲突的旧自启脚本（`ledmode / cpumax / btaudio / usbaudio / tailscale_boot.sh`，改名为 `.disabled`），恢复原厂时改回。
- 所有运行时文件（`.pid` / `.ctl` / 状态）只写 `/tmp`，不写 FAT32 卡。

</details>

### 🎚️ 应用配置与使用

各应用的按键提示显示在屏幕底部；下面只列需要手动准备的内容。

| 应用 / 功能 | 要准备什么 |
| :--- | :--- |
| **Sonata** | 音乐放进 TF 卡 `/Music/`（按文件夹整理即可，封面可内嵌或用 `cover` / `folder` / `front` 图片），或在桌面开启「USB 传歌」后从电脑拷入。歌词用同名 `.lrc`。键位与暗屏参数在 `Apps/SonataBrick/buttons.ini`。 |
| **Sonata「下载」页**（可选） | 需自行在 `Apps/SonataBrick/bin/` 放入 `aarch64` 版 `yt-dlp`、`qjs` 和带 MP3 编码器的静态 `ffmpeg`，覆盖包不附带。下载内容须遵守来源网站条款与当地法律。 |
| **Kikoeru** | 把 `Apps/Kikoeru/config.ini.example` 复制为 `config.ini`，填写 kikoeru-express 的 `server`、`username`、`password`。 |
| **Jellyfin** | 把 `Apps/Jellyfin/config.ini.example` 复制为 `config.ini`，填写服务器地址；账号可填在文件里，或在登录页按 `A` 用 Quick Connect。自定义滤镜：把 GLSL ES 2.0 的 `.glslp` / `.glsl` 放进 `Apps/Jellyfin/shaders/`。 |
| **Tailscale**（可选） | 在「系统设置 → Tailscale」里启动并扫码登录。自建 Headscale 或预授权密钥：`System/bricktodap/daemons/tailscale/config.ini`（字段见同目录 `config.ini.example`）。 |
| **蓝牙** | 在「系统设置 → 蓝牙」里配对；编码与策略在同一页或悬浮控制中心切换。 |

> ⚠️ Kikoeru 与 Jellyfin 使用明文 HTTP，`config.ini` 与 Tailscale 密钥以明文存在 TF 卡上。请只在可信局域网或 Tailscale / WireGuard 隧道内使用，出借或转让 TF 卡前删掉这些文件。

<details>
<summary>🎮 <strong>全局与桌面按键</strong></summary>

| 场景 | 按键 | 功能 |
| :--- | :--- | :--- |
| **全局** | `MENU + SELECT` | 悬浮控制中心（方向键选择，`L2 / R2` 快切，`A` 子菜单，`B` 关闭）。保留原厂系统弹窗时不响应，避免与原厂面板叠在一起 |
| **Sonata** | `MENU + START` | 打开 / 收起悬浮音效面板（`L1 / R1` 切页，左右调节，`L2 / R2` 快切，`A` 子菜单，`Y` 旁路，`START` 从当前位置重载音效，`B` 关闭） |
| | 电源键短按 / 长按 1.5 秒 | 安全息屏（不断音乐） / 关机确认 |
| | `FN` 拨杆、`F1`、`F2` | 自定义动作（`F1` 默认调节亮度：14 档，按住连调，到两端折返） |
| **桌面** | 方向键 / `A` | 选择卡片 / 打开 |
| | `X` | 系统设置 |
| | `MENU` | 快捷菜单（主题、配色、暗屏、亮度、熄屏） |
| **全部应用** | `A` / `Y` / `B` | 启动应用 / 编辑桌面卡片 / 关闭 |
| **卡片编辑器** | 上下 / `A` 或右 | 选择卡位 / 更换应用 |
| | 应用清单中 `L1 / R1` / `A` | 翻页 / 放到该卡位（已在别处则互换） |
| **开机** | 按住 `L2 + R2` | 本次进入原厂界面 |

</details>

### 🔧 排错

<details>
<summary><strong>原厂「应用」里没有「安装 BrickToDAP」，卡上其他内容也都不显示</strong></summary>

多半是 SD 卡**没有被挂载**：原厂界面此时显示的是机身内部存储里自动建立的空目录。常见原因是这张卡以前写过系统镜像，后来在电脑上格式化时只重写了 MBR，卡上还残留旧的 **GPT 分区表头**。TrimUI 的内核会优先采用这份空 GPT，于是找不到真正的 FAT32 分区。

**确认方法**（需要 SSH，见下一节）：

```sh
grep SDCARD /proc/mounts          # 没有输出 = 卡没挂载
grep mmcblk1 /proc/partitions     # 只有 mmcblk1、没有 mmcblk1p1
dmesg | grep GPT                  # 出现 "Alternate GPT is invalid, using primary GPT."
```

**修法一：在电脑上重建分区（会清空整张卡）**

1. 管理员命令行运行 `diskpart`，依次执行 `list disk`、`select disk N`（**务必确认 N 是这张 SD 卡**）、`clean`、`create partition primary`、`exit`。`clean` 会同时抹掉 MBR 和首尾两份 GPT。
2. 格式化为 FAT32。超过 32 GB 的卡 Windows 自带工具不提供 FAT32，可用 guiformat（fat32format）或 Rufus。
3. 重新放入原版卡内容和覆盖包。

**修法二：通过 SSH 只清掉残留的 GPT（不动卡上文件）**

仅当 MBR 分区从第 2048 扇区开始时适用（电脑格式化的卡基本都是）。GPT 只占第 1–33 扇区，在分区之前，清零不影响任何文件。写错设备会损坏数据，动手前务必确认并备份：

```sh
dd if=/dev/mmcblk1 of=/tmp/sd_head.bin bs=512 count=2048   # 先备份卡头 1 MB，并拷回电脑保存
dd if=/dev/zero of=/dev/mmcblk1 bs=512 seek=1 count=33 conv=fsync
reboot
```

重启后 `dmesg` 中应出现 `mmcblk1: p1`，`/mnt/SDCARD` 挂载成功，安装入口出现在「应用」里。

</details>

<details>
<summary><strong>卡上其他内容正常，只是没有「安装 BrickToDAP」</strong></summary>

检查覆盖包是否解压到了卡的**根目录**。Windows「全部解压」默认会多套一层 `BrickToDAP_v0.1.6_StockOverlay/` 文件夹，正确的结果是根目录下直接出现 `System/`、`Apps/`，且 `Apps/BrickToDAPSetup/` 存在。

</details>

<details>
<summary><strong>安装器亮红灯 / 装完没有进入 BrickToDAP</strong></summary>

查看卡上的 `System/bricktodap/install.log`，里面有失败原因和固件版本。开机时如果按住了 `L2 + R2`，会按设计进入原厂界面。

</details>

### 🔑 SSH 远程访问

仅开发和排错需要。

| 固件 | SSH | 说明 |
| :--- | :--- | :--- |
| `1.1.1` | **原厂自带**（OpenSSH，开机自启） | 端口 `22`，账号 `root`，出厂密码 `tina`（官方未注明）；支持 SFTP |
| `1.1.0` | 无 | 需另装 [BrickTools](https://github.com/hugorosario/BrickTools) 并在其中开启 SSH（Dropbear，无 SFTP） |

> ⚠️ 固件 1.1.1 的 SSH 对局域网开放且使用固定的出厂密码。建议登录后立即用 `passwd` 修改。

`scripts/brickdbg.py` 是远程调试工具（执行命令、传文件、截图、按键注入）。设备地址与密码从环境变量 `BRICK_HOST` / `BRICK_PASS`，或用户目录下的 `.brickdbg_host` / `.brickdbg` 读取，不要写进仓库。

### 🛠️ 从源码编译与打包

使用社区工具链镜像 `ghcr.io/loveretro/tg5040-toolchain:latest`（产物须 `<= GLIBC_2.27`）：

```bash
docker run --rm -v "$PWD:/work" \
  -e BUILD_TARGET="libs apps daemons check-headers host-tests verify-glibc package-bundle" \
  ghcr.io/loveretro/tg5040-toolchain:latest bash /work/build/docker-build.sh
```

- 首次编译会联网下载并静态编译 zlib、FFmpeg 解码库、libsoxr、r8brain（`build/build_deps.sh`），结果缓存在 `build/deps/`。
- 覆盖包输出到 `out/dist/BrickToDAP_v<VERSION>_StockOverlay.zip`，版本号取自根目录 `VERSION`。
- 打包前会检查：脚本与配置为无 BOM 的 UTF-8 + LF；所有 ELF `<= GLIBC_2.27`；桌面、设置与守护进程不链接 `libasound`。
- 两组大体积二进制不入库，打包前需自行放置，缺失时只给警告：
  - Kikoeru / Jellyfin 用的静态 `ffmpeg`（[johnvansickle.com/ffmpeg](https://johnvansickle.com/ffmpeg/) 的 arm64 版）→ `build/assets/kikoeru/ffmpeg`，或设置 `KIKOERU_FFMPEG`。
  - Tailscale 官方静态 arm64 二进制（[pkgs.tailscale.com](https://pkgs.tailscale.com/stable/#static)）→ `daemons/tailscale/pkg/bin/tailscale`、`tailscaled`。

| 目录 | 内容 |
| :--- | :--- |
| `libs/` | 静态库：`brick_platform`（输入 / 电源 / 显示）、`brick_ui`（主题 / 绘制 / 双语）、`brick_audio`（EQ / 超采样 / DSD）、`brick_ipc`（`/tmp` 状态与控制文件） |
| `apps/` | `bricktodap` 桌面、`settings_ui` 系统设置、`sonata`、`kikoeru`、`jellyfin`、`dac`（含蓝牙接收）、`gamepad` |
| `kernel/` | DAC 模式用的 USB 声卡与按键内核模块 |
| `daemons/` | `usbaudio`、`btaudio`、`powertuner`、`tailscale` |
| `shared/` | 字体、根证书、主题、启动与安装脚本、覆盖包里的安装器（`overlay/`） |
| `build/` | 依赖编译、Docker 交叉编译与覆盖包打包脚本 |
| `scripts/` | SSH 原子部署、`brickdbg` 远程调试、远程编译触发 |
| `tests/` | 宿主机 C99 单元测试 |
| `LICENSES/` | 许可证全文 |

### ⚠️ 已知问题（v0.1.6）

- 安装器没有屏幕进度，只用指示灯和 `install.log` 反馈。在固件 1.1.1 上测试时没有看到指示灯变色，请以自动重启和 `install.log` 为准。
- 覆盖包本身不带 SSH：固件 1.1.1 原厂自带，固件 1.1.0 需另装 BrickTools。
- 残留旧 GPT 表头的 SD 卡不会被原厂系统挂载，见「排错」。
- USB 传歌期间写入先放在内存里。请先在掌机上关闭「USB 传歌」，再拔线、取卡或关机，否则刚拷入的文件可能不完整。
- 下载队列：失败记录最多保留 16 条，超出时留下的是最早的；Jellyfin 的队列不记录服务器地址，换服务器前请先清空队列。
- Jellyfin 只跟随全局配色，还没有像 Sonata、Kikoeru 那样的布局主题。
- Sonata 以 ≥352.8 kHz 的 24/32-bit PCM 输出到 USB DAC 时（如 44.1/48 kHz 源做 ×8 超采样），播放页动画渲染期间可能出现轻微断流或咔哒声。建议改用 DSD 输出，或选 ×4 及以下倍率（≤192 kHz）。详见 [`apps/sonata/CHANGELOG.md`](apps/sonata/CHANGELOG.md)。
- DSD256 搭配 SoXR 滤波：亮屏和熄屏测试中，开播头几秒有少量断音计数，之后没有再增加。只用一个 USB DAC 测过。
- 蓝牙音量记忆只用一副耳机（WF-1000XM4）测过。没测到：在耳机上调音量、第二副耳机、与 USB DAC 切换、重启后自动重连、软件音量模式。
- DAC 控制模式：`F1` 默认是亮度键，按下只调亮度。想让它发给电脑，请先在「系统设置」里把 `F1` 改成别的动作。
- 没有上机测过：Jellyfin 与 Sonata 的下载、Kikoeru 在重启掌机或断网后的续传、蓝牙接收对特殊曲名和多个播放器的处理及反向控制、手柄重新配对后的摇杆和扳机、DAC 控制模式的 `F1` / `F2`、本版安装包的安装流程。
- 没有充分实测：DAC 模式里的 IR 卷积、Kikoeru 里的新风格和 IR 卷积、自适应降频的长时间播放、充电时的长时间深度休眠、其他型号的 USB DAC。
- Wi-Fi 7 / WPA3 兼容性：本机无线芯片（XR829）仅支持 2.4GHz 802.11b/g/n 与 WPA2-PSK，不支持纯 WPA3（SAE）或强制 PMF（802.11w）；连接部分 Wi-Fi 7 路由器的 2.4GHz WPA2/WPA3 混合热点时，在 40MHz（HT40）与 Wi-Fi 7 / TWT / U-APSD 省电特性下也可能出现发送队列阻塞或自动断连。建议在路由器后台将 2.4GHz 设为 20MHz 频宽、关闭强制 PMF 与 2.4G Wi-Fi 7/TWT，或启用 2.4G 兼容 / IoT 专用 SSID。

### 📝 版本记录

- **v0.1.6**（2026-12-26）：
  - 新增：Sonata 支持整轨 CUE 分轨；Kikoeru、Jellyfin、Sonata 的下载队列在重启应用后保留并自动继续；DAC 模式在电脑断开或小尾巴拔出时给出提醒，控制模式可以使用 `F1` / `F2`（`F1` 要先在系统设置里改掉默认的亮度动作）。
  - 变更：DAC 模式首次使用时，采样率和位深默认「自动」。
  - 修复：蓝牙接收时，含引号或括号的曲名被截断；手机上有多个播放器时可能取不到曲目信息；蓝牙手柄的摇杆和扳机范围描述有误；Kikoeru 退出时会删掉下到一半的文件；Sonata 播放只有一侧有声音的歌曲时，电平表可能不动。
  - 提速：有线 USB 传歌实测约 13 MB/s（原来约 2 MB/s）；自适应降频按新的实测值降低多数组合的频率。
- **v0.1.5**（2026-12-25）：
  - 新增：音效面板的风格页（磁带、黑胶、12 位采样机）、IR 卷积、耳机 Crossfeed；DAC 模式、蓝牙接收与蓝牙手柄三个应用；应用打开和退出的过渡动画；充电上限（默认关）；自适应降频（默认关）；曲库排序；无封面专辑自动生成封面；按耳机记忆蓝牙音量。
  - 变更：`MENU + START` 改为打开音效面板，悬浮控制中心改用 `MENU + SELECT`；息屏省电默认改为均衡档。
  - 修复：内置声卡播放 44.1 kHz 系列时快约 8%；蓝牙耳机按音量键后突然变大声；切换均衡器预设后仍显示上一个名字；Jellyfin 换不同尺寸的视频后闪退；SoXR 滤波输出 DSD 时可能丢数据；过长的歌词改为换行。深度休眠时只允许电源键唤醒，以减少充电时意外亮屏（长时间效果还没有测）。
  - 提速：长滤波、FIR 超采样、DSD64 / 128 / 256 与 DAC 模式的计算。
  - DSD 输出时，音效面板会标明不生效的项目。
- **v0.1.4**（2026-12-21）：Sonata 与桌面端磁带主题重构为透明水晶壳（修复毛玻璃裁切错位与底槽磁带条遮挡、双带盘随进度移带与缠绕环纹、完整磁头机械组压合/退回与磁带微垂动画），切歌触发 `REW` / `FF` 钢琴键按下回弹动画；CD 盒主题新增透视翻折内页盖；唱机与 CD 盒桌面焦点高亮框与图标着色同步插值（`140ms out_cubic`）；修复 `BuMenu` 子菜单首帧透明与偏移、`F1`/`F2` 全局快捷分发、杂志子菜单遮罩与 Jellyfin 电源菜单预设读取。
- **v0.1.3**（2026-12-20）：断电或 SD 卡写满时不再丢曲库、设置和歌单，标签编辑中断后能找回原文件；覆盖升级保留主题与 Sonata 配置；修复 Tailscale 开机自启无法关闭、均衡器状态偶发读错；覆盖包附带许可证文本。
- **v0.1.2**（2026-12-20）：闲置自动暗屏与深度休眠由本项目接管，时长可设；系统弹窗改为跟随主题；实体 `F1` / `F2` 现在有反应了；Sonata 新增胆味模拟（电子管 H2），CD 盒频谱分左右声道。
- **v0.1.1**（2026-12-19）：修复 Kikoeru 续播偶发解码失败与声卡占用时静音空转；系统设置弹窗改为毛玻璃背景。
- **v0.1.0**（2026-12-19）：首个整合版本。5 套布局 × 8 套配色；可自定义的桌面卡片；跟随主题的悬浮控制中心；原版系统覆盖包与一键安装 / 恢复。

### 🙏 致谢与许可

**BrickToDAP © 2026 [Shizzle904](https://github.com/Shizzle904)**；取自或派生自他人的代码，版权仍归原作者。

**整个仓库没有单一许可证**，各部分沿用原项目的许可：Sonata、Kikoeru、Jellyfin、PowerTuner 为 **GPL-3.0**，UsbAudio、Tailscale 组件为 **CC BY-NC-SA 4.0**（非商业）。详见 [`LICENSE.md`](LICENSE.md) 与 [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)。

- Sonata 派生自 Ponjen 的 [Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick)。
- 胆味模拟移植自一位朋友编写的 Glow H2 1.3（GPL-3.0）。
- [FFmpeg](https://ffmpeg.org/)、[libsoxr](https://sourceforge.net/projects/soxr/)、[r8brain-free-src](https://github.com/avaneev/r8brain-free-src)、[PFFFT](https://bitbucket.org/jpommier/pffft)、[libbs2b](https://bs2b.sourceforge.net/)、[bluez-alsa](https://github.com/arkq/bluez-alsa)、[Tailscale](https://tailscale.com/)、[cJSON](https://github.com/DaveGamble/cJSON)、[SDL2](https://www.libsdl.org/)、[stb_image](https://github.com/nothings/stb)、[libretro/glsl-shaders](https://github.com/libretro/glsl-shaders)、[kikoeru-express](https://github.com/Number178/kikoeru-express)、[LoveRetro/tg5040-toolchain](https://github.com/LoveRetro/tg5040-toolchain)、[hugorosario/BrickTools](https://github.com/hugorosario/BrickTools)。

---

<a id="english"></a>

## English

BrickToDAP installs as a **stock OS overlay**: no flashing and no repartitioning. It only swaps the boot UI for its own desktop, and the stock UI is always one step away. The overlay contains:

- **Desktop `bricktodap`**: the music-player home screen you boot into. It launches apps and handles the now-playing bar, quick menu, Wi-Fi and USB music transfer.
- **Three media apps**: Sonata (local lossless / DSD), Kikoeru (LAN voice-work client) and Jellyfin (streaming and offline library).
- **Unified Settings**: system, Tailscale, equalizer, Bluetooth and power in one app.
- **Four resident services**: USB audio (`usbaudio`), Bluetooth audio (`btaudio`), power tuning and overlay control center (`powertuner`), and Tailscale (optional).

This monorepo merges the formerly separate SonataBrick, KikoeruBrick, JellyfinBrick, UsbAudioBrick, BtAudioBrick, PowerTunerBrick and TailscaleBrick projects. Screenshots are in the Chinese section above (themes and layouts are collapsed there); the albums, works, covers, names and lyrics shown in them are generated demo content.

**Standalone app packaging is unverified.** Only the integrated overlay is released. `build/build_standalone.sh` has not been tested and the background services' standalone launch scripts have been removed, so building or installing a single app or service on its own is not supported. The old standalone repositories are no longer updated; their past releases stay frozen.

### ✨ Features

- **Desktop**: five layouts (Turntable, CD Case, Cassette, Magazine, Petal) × eight palettes, now-playing bar with spinning cover, five editable home cards, quick menu, configurable `FN` / `F1` / `F2` keys.
- **Sonata**: in-process FFmpeg decoding, USB DAC passthrough up to 384 kHz `S32_LE`, native DSD64 / 128 / 256, SoC oversampling (11 algorithms), 10-band EQ, a tube (H2) coloration stage, synced lyrics, tag editing, MTP transfer, and CUE sheets for single-file albums (formats Sonata can play; not APE / WV).
- **Kikoeru** (for [kikoeru-express](https://github.com/Number178/kikoeru-express)): browsing, offline downloads with resume, bilingual subtitles, sleep timer, night mode.
- **Jellyfin**: Quick Connect or password login, server-side transcoded streaming with burned-in subtitles, offline cache, RetroArch GLSL filters.
- **DAC mode** (in development, not yet accepted on hardware): connect a computer to the bottom USB-C port and the handheld becomes a USB sound card (44.1-384 kHz, 16 / 24 / 32-bit), played through EQ, tube, crossfeed and oversampling to the speaker, headphones or a USB DAC on the top port. adb and USB music transfer are unavailable meanwhile. Long oversampling filters add 0.4-0.8 s of delay; turn them off for video. Two more modes, "DAC + control" and "Control only", turn the buttons into media keys or a keyboard for the computer; no driver needed. The sample rate and bit depth default to "Auto", so the computer picks; you can also fix them in the menu. Above 192 kHz, at the input or at a USB DAC, a note replaces the meters and the picture stands still, so that drawing cannot disturb the sound.
- **Bluetooth receiver**: a phone plays through the handheld and its sound effects; the buttons control playback. SBC / AAC / aptX / aptX HD. Some players, such as YouTube Music, give no track information.
- **Bluetooth gamepad**: the handheld as a wireless gamepad, keyboard or media remote, no driver needed. Tested on Windows only; it does not present itself as a standard-layout controller yet, so some pages and games show the axes differently.
- **Sound panel (`MENU + START`)** in Sonata and Kikoeru: one colouring style at a time (tube, tape, vinyl, 12-bit sampler), EQ, headphone crossfeed, oversampling, and an impulse-response convolver. Put WAV files (16 / 24 / 32-bit integer or 32-bit float, up to about 1.5 s) in `System/bricktodap/ir/`. DSD passthrough and streams above 192 kHz are left alone.
- **Audio**: automatic routing (USB DAC > Bluetooth > speaker), Bluetooth LDAC / aptX HD / AAC / SBC-XQ, AVRCP volume, auto-pause on disconnect.
- **Power and safety**: idle dimming and deep sleep with adjustable times, themed system pop-ups, safe screen-off with the power key, automatic fallback to the stock UI.

### 📦 Installation (stock OS overlay)

Target: TrimUI Brick stock firmware. Install and restore are verified on hardware with `1.1.0` and `1.1.1` (the latter with the v0.1.5 package).

1. **Download** `BrickToDAP_v0.1.6_StockOverlay.zip` from [Releases](../../releases); check it against the matching `.sha256`.
2. **Extract to the SD card root**. You get `System/`, `Apps/` and `README_BrickToDAP.txt`; merge them with existing folders.
3. **Run the installer**: boot the stock UI and run **"Install BrickToDAP"** from Apps.
   - Amber LED = installing; green = done, the device reboots into BrickToDAP after about 2 s.
   - Red = failed: you stay in the stock UI, and the reason is in `System/bricktodap/install.log`.
4. **First run**: join Wi-Fi in Settings, then configure the apps as below.

**Back to the stock UI**: hold `L2 + R2` at power-on for one boot, or use All Apps → **"Restore Stock UI"** and reboot.

**Upgrading**: extract the new overlay on top. Your desktop theme, home cards, app settings and server configs are kept. Coming from v0.1.1 or earlier, run the installer once more (the boot wrapper changed). Coming from v0.1.5: if you ever changed a DAC mode setting, set its sample rate and bit depth to "Auto"; if you used the Bluetooth gamepad, remove the pairing on the computer and pair again.

### 🎚️ Setting up the apps

| App / feature | What you provide |
| :--- | :--- |
| **Sonata** | Music in `/Music/` on the card, or copy it over with "USB transfer". Lyrics as `.lrc` files with the same name. Key bindings in `Apps/SonataBrick/buttons.ini`. |
| **Sonata Download tab** (optional) | `aarch64` `yt-dlp`, `qjs` and a static `ffmpeg` with an MP3 encoder in `Apps/SonataBrick/bin/`; not shipped. Follow the source site's terms and your local law. |
| **Kikoeru** | Copy `Apps/Kikoeru/config.ini.example` to `config.ini`; set `server`, `username`, `password`. |
| **Jellyfin** | Copy `Apps/Jellyfin/config.ini.example` to `config.ini`; set the server, then log in from the file or with Quick Connect (`A` on the login page). |
| **Tailscale** (optional) | Start it in Settings and scan the QR code. For Headscale or a pre-auth key, edit `System/bricktodap/daemons/tailscale/config.ini`. |
| **Bluetooth** | Pair in Settings. |

> ⚠️ Kikoeru and Jellyfin use plain HTTP, and passwords and Tailscale keys are stored in plain text on the SD card. Use them on a trusted LAN or inside a Tailscale / WireGuard tunnel, and delete those files before lending the card.

### 🔧 Troubleshooting

- **The installer entry is missing and nothing else from the card shows**: the card is probably not mounted because of a stale GPT header left by an old system image. In an elevated prompt run `diskpart`, `list disk`, `select disk N` (make sure it is the SD card), `clean`, `create partition primary`, then format as FAT32 and copy your files back. This erases the card. The Chinese section above also describes a file-preserving fix over SSH.
- **The rest of the card shows, but the installer does not**: extract to the card root, without the extra folder that Windows "Extract All" adds.
- **Red LED**: read `System/bricktodap/install.log`.

### 🔑 SSH access

Firmware `1.1.1` ships OpenSSH (port 22, `root`, factory password `tina`); change it with `passwd`. Firmware `1.1.0` needs BrickTools. `scripts/brickdbg.py` reads the device address and password from `BRICK_HOST` / `BRICK_PASS`, or `.brickdbg_host` / `.brickdbg` in your home directory.

### 🛠️ Building

```bash
docker run --rm -v "$PWD:/work" \
  -e BUILD_TARGET="libs apps daemons check-headers host-tests verify-glibc package-bundle" \
  ghcr.io/loveretro/tg5040-toolchain:latest bash /work/build/docker-build.sh
```

The first build downloads and compiles zlib, the FFmpeg decoder libraries, libsoxr and r8brain into `build/deps/`. Two sets of large binaries are not tracked and are only warned about if missing: a static arm64 `ffmpeg` at `build/assets/kikoeru/ffmpeg` (or `KIKOERU_FFMPEG`), and the official static arm64 `tailscale` / `tailscaled` in `daemons/tailscale/pkg/bin/`.

### ⚠️ Known issues (v0.1.6)

- The installer has no on-screen progress; it reports through the LED and `install.log` only. In tests on firmware 1.1.1 no LED colour change was seen, so go by the automatic reboot and `install.log`.
- SD cards with a stale GPT header are not mounted by the stock OS.
- During USB music transfer, writes are held in memory first. Turn USB transfer off on the handheld before unplugging, removing the card or powering off, or the last files may be incomplete.
- Download queues keep at most 16 failed entries, and the oldest ones stay. The Jellyfin queue does not record the server address: clear it before switching servers.
- Jellyfin follows the global palette only; it has no layout themes yet.
- When Sonata sends 24/32-bit PCM at 352.8 kHz or above to a USB DAC, you may hear small dropouts while the Now Playing page is animating. Use DSD output, or ×4 or lower.
- DSD256 with a SoXR filter: in screen-on and screen-off tests a few dropouts were counted in the first seconds of playback and none after that. Tested with one USB DAC only.
- Bluetooth volume memory was tested with one headphone (WF-1000XM4) only. Not tested: changing the volume on the headphone, a second headphone, switching to and from a USB DAC, reconnecting after a reboot, software volume mode.
- DAC control mode: `F1` is the brightness key by default and is not sent to the computer. Give `F1` another action in Settings first.
- Not tested on hardware: downloads in Jellyfin and Sonata; resuming Kikoeru downloads after a device reboot or a network loss; unusual track titles, several players and playback control with the Bluetooth receiver; gamepad sticks and triggers after pairing again; `F1` / `F2` in DAC control mode; installing this version's package.
- Not fully tested on hardware: the IR convolver in DAC mode; the new styles and the convolver in Kikoeru; long sessions with adaptive clocking; long deep sleep while charging; other USB DAC models.
- Wi-Fi 7 / WPA3 compatibility: the onboard radio (XR829) supports 2.4GHz 802.11b/g/n and WPA2-PSK only; pure WPA3 (SAE) and required PMF (802.11w) are unsupported. With some Wi-Fi 7 routers on a 2.4GHz WPA2/WPA3 mixed SSID, 40MHz (HT40) and Wi-Fi 7 / TWT / U-APSD power-saving features can also trigger TX queue stalls or automatic disconnects. Set 2.4GHz to 20MHz with PMF optional/off and disable 2.4GHz Wi-Fi 7/TWT, or use a dedicated 2.4GHz IoT / compatibility SSID.

### 📝 Changelog

- **v0.1.6** (2026-12-26):
  - Added: CUE sheets for single-file albums in Sonata; download queues in Kikoeru, Jellyfin and Sonata survive a restart and continue by themselves; DAC mode tells you when the computer or a USB DAC is disconnected, and its control modes use `F1` / `F2` (`F1` needs another action in Settings first; its default is brightness).
  - Changed: DAC mode starts with sample rate and bit depth on "Auto" when it has no saved settings.
  - Fixed: with the Bluetooth receiver, titles with quotes or brackets were cut off, and track information could be missing with several players on the phone; the gamepad described its stick and trigger range wrongly; Kikoeru deleted a half-finished file on exit; Sonata's level meters could stay still when only one side has sound.
  - Faster: wired USB music transfer measured about 13 MB/s (about 2 MB/s before); adaptive clocking uses lower clocks for most combinations, based on new measurements.
- **v0.1.5** (2026-12-25):
  - Added: style page (tape, vinyl, 12-bit sampler), IR convolver and headphone crossfeed; three new apps: DAC mode, Bluetooth receiver and Bluetooth gamepad; app launch and exit transitions; charge limit (off by default); adaptive clocking (off by default); library sorting; generated covers for albums without one; Bluetooth volume remembered per headphone.
  - Changed: `MENU + START` now opens the sound panel and the control center moved to `MENU + SELECT`; the screen-off power saving default is now Balanced.
  - Fixed: the built-in sound card ran about 8% fast at 44.1 kHz family rates; Bluetooth headphones could jump to a loud volume after a volume key press; the equalizer row kept showing the previous preset name; Jellyfin crashed after switching between video sizes; SoXR filters could lose data with DSD output; long lyrics now wrap. Only the power key may end deep sleep, to reduce unwanted wake-ups while charging (long-term effect not tested yet).
  - Faster: long filters, FIR oversampling, DSD64 / 128 / 256 and DAC mode.
  - With DSD output, the sound panel marks the items that have no effect.
- **v0.1.4** (2026-12-21): redesigned the Cassette theme in Sonata and the desktop shell with a transparent crystal shell (fixed frosted-strip crop and hidden tape path, concentric progress-driven reels, full animated head mechanism with tape sag on pause) plus tactile `REW`/`FF` piano-key press rebound on track change; added a perspective-flipped booklet lid to the Jewel CD theme on both Sonata and desktop; synced Turntable and Jewel CD desktop focus ring and icon tinting (`140ms out_cubic`); fixed `BuMenu` submenu first-frame flicker, global `F1`/`F2` quick-key dispatch, Magazine submenu scrim, and Jellyfin power-menu preset readout.
- **v0.1.3** (2026-12-20): power loss or a full SD card no longer loses the library, settings or playlists, and an interrupted tag edit can be recovered; overlay upgrades keep the theme and Sonata settings; fixed Tailscale autostart that could not be turned off and an occasional wrong equalizer state; the overlay now ships license texts.
- **v0.1.2** (2026-12-20): idle dimming and deep sleep, themed system pop-ups, working `F1` / `F2`, the tube (H2) stage and a stereo CD-case spectrum.
- **v0.1.1** (2026-12-19): Kikoeru decode and busy-sound-card fixes; frosted-glass settings popups.
- **v0.1.0** (2026-12-19): first integrated release.

### 🙏 Credits and licenses

**BrickToDAP © 2026 [Shizzle904](https://github.com/Shizzle904)**; code taken or derived from others remains the copyright of its authors.

There is **no single license for the whole repository**: Sonata, Kikoeru, Jellyfin and PowerTuner are **GPL-3.0**; the UsbAudio and Tailscale components are **CC BY-NC-SA 4.0** (non-commercial). See [`LICENSE.md`](LICENSE.md) and [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md). Sonata is a fork of [Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick) by Ponjen; the tube stage is ported from Glow H2 1.3 by a friend of the maintainer.
