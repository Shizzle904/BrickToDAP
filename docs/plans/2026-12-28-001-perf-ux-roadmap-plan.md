# BrickToDAP 性能与操作体验全景优化计划

> 生成日期：2026-12-28
> 审计范围：`apps/`（8 个应用）、`libs/`（4 个共享库）、`daemons/`（4 个守护进程）、`shared/scripts/`、`build/`、`docs/TODO.md` 与 `docs/plans/`
> 性质：纯代码静态审计形成的长期演进路线图（不含明文凭证与内网地址）

---

## 一、背景与硬件/架构基线

| 维度 | 硬件与约束 | 对设计与优化的直接影响 |
| :--- | :--- | :--- |
| **SoC / 内存** | Allwinner A133P（4× A53 @ 1.8 GHz），1 GB RAM | 严格控制空载唤醒率、主线程同步解码与全量数组驻留 |
| **屏幕与交互** | 1024×768 无触控 IPS，十字键 + A/B/X/Y + L1/R1/L2/R2 + 侧面 Fn 拨片 | 强依赖长按连发、分页跳转、快捷键一致性与文字排版清晰度 |
| **存储与无线** | FAT32 SD 卡，XR829 2.4 GHz Wi-Fi | FAT32 `stat()`/重命名/小文件写放大显著；2.4 GHz 弱网易抖动 |
| **运行库红线** | `<= GLIBC_2.27`；UI 与守护进程零 `libasound` 依赖 | 交叉编译与新引入库必须严守符号版本与架构分层 |
| **外设事实** | RGB LED 可编程；**确认无震动马达** | 所有无屏/操作反馈均通过 RGB LED 与主题 `brick_osd` 承载，不规划触觉马达方案 |

### 八条完整用户旅程视角

1. **开机与回桌面**：冷启动 → 桌面呈现 → 启动应用 → 退出回到桌面（当前开机 P0+P1+P2 已完成，重点转向“退出回桌面”与“开机即听”）。
2. **口袋盲操与通勤**：熄屏/暗屏切歌、暂停、调音量、Fn 拨片锁键、防误触、RGB LED 微光指示。
3. **本地万级曲库（Sonata）**：扫描入库 → CUE 解析 → 搜索/字母跳转 → 队列编辑 → 切歌与封面/歌词渲染 → 持久化。
4. **ASMR / 有声书 / 播客（Kikoeru）**：弱网流式起播 → 断点续播 → 搜索筛选 → 离线下载队列 → 快进退/A-B 复读/倍速 → 外挂字幕。
5. **影音流媒体（Jellyfin）**：局域网/远程切换 → 原画直连 vs 转码故障自诊断 → 播放续看 → 离线缓存管理。
6. **外设扩展（USB DAC / 蓝牙 / 手柄）**：热插拔联动 → 编解码与电量 → 低功耗防烧屏 → 多平台键位映射。
7. **音频听感调校（EQ / Tube / IR / 音量）**：无爆音切换、高敏 IEM 细粒度音量、跨路由一致体验、低功耗音频流水线。
8. **升级、备份与排障**：无损升级保留配置、FAT32 掉电安全、打包瘦身、存储清理、脱敏诊断导出。

---

## 二、P0：立竿见影的“隐形电老虎 / 阻塞卡顿 / 高危体验缺陷”

> 目标：优先消除无意义后台唤醒、熄屏盲操失效、退出应用重加载卡顿、脚本串行阻塞以及升级丢配置风险。

### [已完成] P0.1 守护进程与外设轮询唤醒风暴消除

- **USB 音频守护进程**（`daemons/usbaudio/src/daemon.c`）
  - **现状**：接入 USB DAC 后即使完全静音空闲，仍以约 60 ms 周期高频轮询共享内存音量（同步 `keymon` 状态）；且设备热拔出时未像蓝牙路径那样自动联动暂停当前播放器，可能导致声音意外切回外放。
  - **优化（已完成）**：新增非独占（无 `EVIOCGRAB`）内置音量键 evdev 监听 `g_volkey_fd`，仅在物理 VOL+/VOL- 按下后的 800 ms 窗口内切回 60 ms 突发同步（`usbdsd_active` 空闲 250 ms，其余空闲 1500 ms；若监听节点不可用自动回退 60 ms）；检测到 USB DAC 在 `BI_ROUTE_USB` 激活态热拔出时联动暂停 `Sonata`/`Kikoeru`/`Jellyfin` 并弹主题 OSD。
- **蓝牙音频守护进程**（`daemons/btaudio/src/daemon.c`）
  - **现状核实与优化（已完成）**：主循环原为 100/200 ms 轮询 `/tmp` 标志位；代码核实 `popen("bluetoothctl")`（L494）仅在磁盘无配对设备时以 ≥15 s 节流兜底、`popen("dbus-send")`（L1721）仅在显式操作内执行，故保持不动。新增 `/tmp` `inotify` 监听 `g_bt_tmp_ino_fd` 即时唤醒 `btaudio_reload` / `btaudio_cmd` / `audio_route`，并将空闲睡眠分片放宽为“播放中 100 ms / 已连空闲 400 ms / `hci0` 开未连 1500 ms / 蓝牙关闭 3000 ms”。
- **空闲策略守护进程**（`daemons/powertuner/src/brick_idle.c`）
  - **优化（已完成）**：修复 `if (now >= next_check || g_dim_owned)` 导致的暗屏热循环 bug；移除会产生唤醒风暴的 `/tmp` `IN_DELETE` `inotify` 监听（保留 `/dev/input` 监听，由 5 s `CHECK_MS` 维持 `hold_stock_timer()`）；为 `keymon_alive()` 与 `video_running()` 增加 PID 缓存（熄屏跳过视频扫描）；对 `bp_idle_config_load()` 增加 `stat` mtime/size 门控避免无变动重读 SD 卡。
- **蓝牙手柄应用**（`apps/gamepad/src/main.c`、`pad_input.c`）
  - **现状核实与优化（已完成）**：核实 `bi_powertuner_adapt()` 已有 5 s 写去重，无需额外改动；将 `input_thread()` 轮询超时改为按需动态调整（透传态 `menu_down`/脉冲期 16 ms，其余 100 ms；UI 态长按连发期 30 ms，其余 120 ms，`js0` 事件仍零延迟唤醒）；将 `read_fn_gpio()` 改为常驻 fd + `pread()` 复用，消除每次轮询 `open/close`。

### [已跳过 - 保持原样] P0.2 口袋熄屏盲操修复

> 用户决定：**保持原样，熄屏防止口袋中误触**。未改动 `apps/sonata/src/app/input_ctl.c`、`app_actions.c` 与 `apps/dac/src/main.c` 的熄屏拦截逻辑。

### [已完成] P0.3 退回桌面零卡顿切换 & OSD 字体常驻

- **桌面回退重加载消除**（`apps/bricktodap/src/app_registry.c`、`home_view.c`、`main.c`）
  - **优化（已完成）**：将 `bu_lang_reload()` / `bu_theme_reload_if_changed()` 前移至 `bu_gfx_init()` 之前并移除其后的重复 `bu_font_reload()`；将黑胶/CD 程序化像素缓冲（`g_vinyl_px` / `g_cd_px` / `g_cd_sheen_px`）与 GPU 纹理分离，缓冲跨 `home_view_shutdown()` 常驻且 `ensure_static_tex(lay)` 按当前布局按需上传；新增 `app_registry_rescan_if_changed()`，仅在 `/mnt/SDCARD/Apps` 目录 `mtime` 变更时重扫应用列表。
- **OSD 启动转场字体句柄持久化**（`daemons/powertuner/src/osd_splash_ctl.c`）
  - **现状核实与优化（已完成）**：`brick_osd.c` Toast 字体与 `osd_render.c` HUD 字体本身已常驻复用；实际重复开关字体发生在 `osd_splash_ctl.c` 的 `text_mask()`。已新增 `g_sp_font_glyph` / `g_sp_font_title` 常驻句柄与 `sp_ensure_fonts()`，仅在主题字体路径变更时重建。

### [已完成] P0.4 深度休眠 & USB 传歌去串行阻塞

- **深度休眠并行化**（`shared/scripts/deep_sleep.sh`）
  - **优化（已完成）**：休眠前并行停止 `btaudio` / `usbaudio` / `powertuner` / `tailscale` 守护进程（统一 8 s 有界等待 + 超时回收）；唤醒后台子进程中并行恢复蓝牙、Wi-Fi 与 `boot_brickcore.sh`，全部完成后再拉起可选服务。
- **USB 传歌消除 5 秒硬冻结**（`shared/scripts/usbmusic.sh`、`apps/bricktodap/src/main.c`）
  - **优化（已完成）**：`usbmusic.sh` 新增 `wait_mtp_gone()` / `wait_mtp_up()` 替代硬编码 `sleep 1` / `sleep 2`，将 `fix_windows()` 两处 UDC 等待缩短为 `0.3 s`；桌面端改为 `start_usbmusic_async()` 异步拉起并在主循环 `waitpid(..., WNOHANG)` 非阻塞回收更新状态与弹 Toast，启动子应用/休眠/关机/退出前等待进行中的切换完成。

### [已完成] P0.5 打包瘦身与配置/FAT32 安全

- **消除字体双份打包**（`build/build_bundle.sh`、`apps/kikoeru/src/ui_bridge.c`）
  - **优化（已完成）**：移除 `build_bundle.sh` 中对 `System/bricktodap/fonts/`（约 `17.36 MB`）的重复拷贝，统一仅打包至规范路径 `System/fonts/`；同步更新 `apps/kikoeru/src/ui_bridge.c` 的字体回退路径至 `/mnt/SDCARD/System/fonts`。
- **升级不覆盖用户配置（核实已受保护）**
  - **核实结果**：`apps/kikoeru/brickos.mk` 与 `apps/jellyfin/brickos.mk` 均仅打包 `config.ini.example`，不打包运行态 `config.ini`，升级覆盖不会冲掉用户配置，无需额外改动。
- **FAT32 原子写入与 `fsync` 落盘统一**
  - **优化（已完成）**：在 `libs/brick_ipc/src/bi_core.c`（`bi_write_file_atomic` 非 `/tmp/` 路径）、`apps/gamepad/src/cfg.c`、`libs/brick_platform/src/bp_idle_conf.c`、`bp_input.c`、`bp_led.c`、`apps/settings_ui/src/pages/equalizer/audio_ctrl.c`、`apps/settings_ui/src/pages/tailscale/ts_ctrl.c`、`apps/kikoeru/src/download.c` 及 `daemons/btaudio/src/daemon.c`（`bluetoothd` 补丁写入）统一补充 `fflush()` + `fsync(fileno(...))` 再 `rename()`，防范 SD 卡掉电导致 0 字节损坏。

---

## 三、P1：核心引擎（`brick_ui` / `brick_audio`）与跨应用一致性升级

### P1.1 `libs/brick_ui` 渲染提速与画质抛光

- **字体缓存与换行算法**（`libs/brick_ui/src/bu_font_cache.c` L299-308、L630-645）
  - **问题**：
    - `bu_draw_text_wrap` 逐码点测量存在 $O(N^2)$ 复杂度，长文本列表帧率骤降；
    - 文本缓存键绑定 RGB/Alpha 颜色，导致淡入淡出动画、选中高亮色变化每帧都重新执行 `TTF_RenderUTF8_Blended` 生成新表面。
  - **优化**：
    - 将颜色从缓存键中剥离（统一渲染白色字形贴图），绘制时使用 `SDL_SetTextureColorMod` / `SDL_SetTextureAlphaMod` 零成本着色与透明度动画；
    - 对换行布局按 `(slot, text_hash, maxw, maxh)` 建立结果缓存，并使用二分或增量累计宽度替代 $O(N^2)$ 循环测量。
- **离屏渲染与画质细节**（`libs/brick_ui/src/bu_gfx.c` L30、L188、L213、L229）
  - **问题**：毛玻璃离屏纹理 `g_frame_tex` 在无模态框时仍常驻重定向全屏帧，平白多一次全屏渲染目标切换与拷贝；高分封面整数降采样易出现摩尔纹；主色提取简单均值容易变成浑浊灰褐色。
  - **优化**：
    - 仅在毛玻璃模态框/弹窗激活期间启用 `g_frame_tex` 离屏捕获，常规浏览直绘主缓冲；
    - 缩略图缩小引入高质量双线性/多级降采样与抗锯齿圆角遮罩；
    - 主色提取改为饱和度加权聚类，避免深浅背景配色发灰。
- **通用组件手感**（`libs/brick_ui/src/bu_widgets.c`）
  - 为超出屏幕高度的 `BuMenu` 补齐平滑滚动与可视窗口裁剪，防止底部菜单项被截断；
  - 修复网格布局最后一行项数不足时的隐形列偏移，避免十字键按下去焦点消失；
  - 统一软键盘（OSK）方向键长按连发，并增加常用快捷操作（`X` 退格、`Y` 清空/大小写、`L1/R1` 移动光标）。

### P1.2 `libs/brick_audio` 听感与播放品质抛光

- **De-pop 无爆音淡入淡出**：在播放/暂停、切歌、Seek 跳转与采样率切换瞬间，在音频管线出口注入 5–15 ms 余弦淡出/淡入斜坡，彻底消除咔哒声与直流偏置冲击。
- **高敏 IEM 精细感知音量曲线**：在现有线性/匹配扬声器曲线基础上，补充针对高灵敏度耳塞优化的 **40/60 级细分对数 dB 曲线** 与可选最大音量护耳上限（防误触炸耳）。
- **声道平衡（L/R Balance）与相位选项**：在系统音频设置与播放器快捷面板增加轻量 L/R 平衡调节（±10 档），照顾偏音耳机与单耳听音需求。
- **ReplayGain 响度均衡**：优先读取标签内 `REPLAYGAIN_TRACK_GAIN` / `ALBUM_GAIN`（附防削波 Limiter），解决随机播放不同专辑时忽大忽小的问题。

### P1.3 全系应用手感与外设界面统一

- **按键与长按连发一致性**
  - 统一 8 个应用的导航规范（`A` 确认 / `B` 返回 / `L1/R1` 翻页或切标签 / `Select` 或 `Menu` 呼出上下文菜单），并统一启用 `260 ms` 首延 + `65 ms` 周期的方向键长按连发。
- **USB DAC 接收器应用**（`apps/dac/src/main.c`、`panel.c`）
  - 将无条件 33 ms（30 FPS）重绘循环（L612）改为事件驱动：仅表头电平变化/按键/弹窗时重绘；
  - 为 `apps/dac/src/main.c` L118 的 `TTF_RenderUTF8_Blended` 增加文本贴图缓存，降低常驻 CPU/GPU 负载；
  - 补齐底层引擎已支持但界面未暴露的 **IR 卷积 / 风格音效（Style FX）** 控制入口；
  - 增加 **自动息屏防烧屏**（保持 DAC 数据流稳定不休眠，仅关背光/微弱浮动指示），并确保主机重连或采样率变化时自动重建捕获流不失步。
- **蓝牙手柄应用**（`apps/gamepad/src/main.c`、`bt_hid.c`、`ui_view.c`）
  - 增加 **Switch（Nintendo）/ Xbox / DirectInput** 一键键位映射预设（解决 A/B、X/Y 跨平台错位）；
  - 解除界面仅显示 5 台已配对设备的硬限制；
  - 在界面展示信号强度（RSSI）与低电量告警，并协调 `Menu` 键归属避免与覆盖层守护进程双重触发。

---

## 四、P2：大曲库（Sonata）与弱网流媒体（Kikoeru / Jellyfin）深度加速

### P2.1 Sonata 万级曲库丝滑化

- **秒开启动与增量扫描**（`apps/sonata/src/library/library_scan.c`、`cue_parser.c`）
  - **现状**：启动期单线程同步遍历目录，且每首歌重复解析 CUE 文件、无断点存档、扫描过程冻结 UI；使用纯文本 TSV 全量载入内存（大曲库峰值可达数十 MB）。
  - **优化**：
    1. 启动时优先读取已有索引**立即进入 UI**，扫描放到后台线程执行，顶部仅显示非阻塞进度条；
    2. 对 CUE 文件按 `(path, mtime, size)` 缓存解析结果，消除同专辑多轨重复解析；
    3. 按目录/文件增量 `mtime` 比对并定期写 Checkpoint，中断重启不丢进度；
    4. 中期评估将大索引迁移至紧凑二进制或只读索引分片，降低常驻内存与解析耗时。
- **封面解码与皮肤渲染去卡顿**（`apps/sonata/src/library/artwork.c`、`ui/art_loader.c`、`screens/scr_now.c` L309-335、`screens/skin_now.c` L757）
  - 按封面图像内容哈希去重写入磁盘缩略图缓存（同一专辑多首歌共享一份缩略图，大幅减少 FAT32 小文件与重复提取）；
  - 同专辑切歌不清空复用已加载封面纹理；
  - 将 `SDL_RenderReadPixels` 动态模糊回读与逐像素圆角计算移出主渲染线程（放到 worker 线程预计算并缓存为小纹理），消除切歌瞬间掉帧；
  - 消除渲染热路径里的同步 `stat()`、`glob()` 与 UI 线程内解析 IR FFT 分区元数据（改为缓存探针）。
- **检索、队列与大列表可用性**（`apps/sonata/src/browse/browse_index.c` L449、`screens/scr_browse.c` L546、`screens/scr_search.c`、`app/app_actions.c`）
  - 引入轻量级 **拼音首字母 + 假名折叠映射表**，解决中文/日文曲目全部塌缩进同一杂项桶导致字母跳转失效的问题；
  - 搜索结果支持按“曲目 / 专辑 / 歌手”分组，并支持 **“插播下一首” / “追加到队列”** 而不暴力覆盖当前播放队列；
  - 解除队列视图 2000 项硬截断（虚拟列表渲染）；修复队列含重复曲目时总定位到第一处的问题（改用索引而非仅路径匹配）；
  - 持久化自定义队列顺序，支持队列内上下重排与另存为歌单；
  - 移除在实时音频互斥锁内执行线性播放列表扫描的代码路径，避免音频欠载与 UI 互卡。
- **长句歌词滚动与双语排版**（落实 `docs/TODO.md` 待办）
  - 为超宽歌词引入平滑横向滚动（Marquee）或自适应折行高度，避免被强制截断为省略号；
  - 优化磁带、花信等紧凑皮肤在“原文 + 译文”双语模式下的垂直分配，保障当前句完整可读；
  - 将歌词加载改为异步并补齐 GBK / Shift-JIS / Big5 / UTF-8 自动编码探测（复用 `cue_enc_tables.h` 经验）。

### P2.2 Kikoeru 与 Jellyfin 传输层及弱网抗抖重构

- **共享问题**（`apps/kikoeru/src/http.c` L857、`apps/jellyfin/src/http.c` L1007）：
  - 均硬编码 `Connection: close`，每个 API/封面请求都重新建连并销毁 fd；
  - 响应缓冲按收到 chunk 精确 `realloc()`，大 JSON/封面下载退化为 $O(N^2)$ 拷贝；
  - 均缺少 `Accept-Encoding: gzip` 压缩与 HTTPS 支持；
  - 缺少全局取消/中止标志，页面切换后后台线程仍被 10–15 s 超时死锁阻塞；
  - 文件下载采用小块高频写盘，放大 FAT32 写入延迟。
- **统一重构方案**：
  1. 实现轻量级 **同源 HTTP/1.1 Keep-Alive 单连接/双连接池**（自动处理服务端关闭与重发）；
  2. 响应与读取缓冲改用 **2× 指数扩容**（初始 8–16 KB），彻底消除二次方拷贝；
  3. 增加 `Accept-Encoding: gzip` 请求与流式解压，显著降低 2.4 GHz 弱网下列表 JSON 体积；
  4. 为 DNS、连接、读写全阶段串联 `abort` 标志与总截止时间（Deadline），切页/退出即刻打断阻塞请求；
  5. 下载落盘增加 128–256 KB 内存写缓冲合并写入，并在断点续传前校验服务端 `Content-Range` 与本地 `.part` 大小一致性；
  6. 中期评估引入精简 mbedTLS/系统 OpenSSL 动态加载以支持反向代理 HTTPS。

### P2.3 Kikoeru 音频流、下载与专属体验完善

- **流媒体抗弱网**（`apps/kikoeru/src/engine.c`）
  - 补齐 ffmpeg `-rw_timeout` 参数，防止 Wi-Fi 掉包时读阻塞无限挂死；
  - 精确区分“正常到达曲尾”与“弱网提前 EOF”，提前断开时自动触发同曲断点续播重试而非误判切下一首；
  - 预取缓存池保留当前播放曲目索引，避免回退或重放时重复请求与重启 ffmpeg；
  - 取消预取线程时先置位中止网络 socket 再 `pthread_join`，避免卡死解码主线程。
- **下载队列与启动速度**（`apps/kikoeru/src/download.c`）
  - 持久化队列启动前等待网络与认证 Token 就绪，消除开机冷启动瞬时全失败；
  - 瞬时网络失败增加指数退避自动重试（如 2s / 5s / 15s）；
  - 批量操作时合并元数据落盘，消除 $O(N^2)$ 反复全量序列化写 FAT32；
  - 将启动期的目录清理与大量 `stat()` 移入后台工作线程，并为主封面补充磁盘缓存（消除重复下载与主线程 prune）。
- **核心发现与 ASMR/有声书功能补全**（`apps/kikoeru/src/main.c`）
  - 补齐 **关键词 / RJ 号 / 社团 / 声优多标签搜索筛选**；
  - 支持直接读取本地工作目录树下的外挂 `.lrc` / `.vtt` 字幕文件；
  - 新增 **±10 s / ±30 s 快捷跳转**、**A-B 区间复读**、**0.75×–2.0× 倍速播放**（保持音调）；
  - 补齐长列表加速与 `L1/R1` 整页跳转。

### P2.4 Jellyfin 诊断透明化与多网络切换

- **报错可读化与一键直连兜底**（`apps/jellyfin/src/http.c`、`vplayer.c` L157、`main.c` L3378）
  - 解析 HTTP 4xx/5xx 响应体与 ffmpeg 错误日志尾部：当服务端转码失败（例如显卡显存不足导致 HTTP 500）时，不再只显示笼统的 `"Error opening input files"` 或状态码，而是给出清晰中文诊断并提供 **“一键切换原画直连（DirectPlay）重试”** 按钮。
- **多服务器/网络档案一键切换**：支持预置“局域网地址 / Tailscale 远程地址”双通道，探测不可达时自动提示切换，免去在无触控小屏用软键盘反复改 IP。
- **观影与离线体验**：增加倍速播放、跳过片头/快捷 ±10 s/±30 s 跳转，以及可视化的离线缓存列表与空间清理。

---

## 五、P3：想象力拓展——面向全场景的“口袋级 Hi-Fi DAP”体验跃迁

> 在性能和核心稳定性达标后，充分释放 TrimUI Brick 物理形态与双系统架构潜力的特色方向。

### P3.1 开机即听（Instant Resume）
- 在系统设置提供 **「启动行为」** 选项：
  1. 进入桌面（默认）；
  2. 恢复上次退出前的应用；
  3. 开机直达 Sonata 并可选自动续播上次曲目（对通勤用户可将开机到出声体验压缩到极致）。

### P3.2 全局悬浮快捷控制板（Quick Panel）
- 依托常驻的 `brick_osd` 图层，在任何应用内按组合键（如 `Menu + Y` 或长按某快捷组合）呼出半透明悬浮面板，**无需退回桌面或设置页**即可一键切换：
  - 输出路由（扬声器/耳机 / 蓝牙 / USB DAC）；
  - EQ 开关与预设快切；
  - 睡眠定时器（15 / 30 / 60 分钟）；
  - 屏幕亮度与一键熄屏纯听模式；
  - 当前采样率 / 电量 / 性能档位速览。

### P3.3 压榨 Brick 独有硬件：RGB LED 无屏语言 & Fn 拨片场景
- **RGB LED 微光状态语言**（可开关，支持“夜间全灭”防光污染）：
  - 音频规格色：DSD / Hi-Res / 无损 / 有损不同微光色调；
  - 蓝牙编码色：LDAC / aptX HD / AAC / SBC 快速辨识；
  - 系统状态：护电模式常微亮、低电慢呼吸提醒、睡眠倒计时最后 5 分钟缓暗。
- **Fn 实体拨片场景化扩展**：除现有锁键/熄屏/静音外，增加可选场景：
  - **纯享省电模式**：拨动后一键熄屏 + 切低频自适应档 + 关闭无关 LED；
  - **EQ / 直通 A-B 盲听对比**：拨动瞬间切换音效旁路与当前预设，方便发烧友实时听音辨析；
  - **有声书/ASMR 书签打点**：拨动一次记录当前时间点并短促灯效确认。

### P3.4 轻量级手机协同 Web 伴侣（解放十字键）
- 按需在设置页一键启停（默认关闭，零常驻功耗），提供局域网二维码扫码入口：
  - 在手机浏览器里直接填写 Kikoeru / Jellyfin 服务器地址、账号密码与 Wi-Fi 配置（彻底告别十字键输长串 URL）；
  - 无线上传音乐 / `.lrc` 歌词 / 封面 / IR 脉冲文件至 SD 卡对应目录；
  - 极简手机遥控页（切歌、音量、路由切换、看当前歌词）。

### P3.5 蓝牙多设备快切与耳机电量显示
- 通过 HFP AT 指令或 GATT Battery Service 解析已连耳机/音箱电量并在状态栏与 OSD 展示；
- 支持已配对列表内一键无缝切换目标耳机（先优雅断开旧设备再触发连接，自动恢复播控）；
- 连接意外中断时启用短周期智能退避重连，避免无休止高频扫描耗电。

### P3.6 听音仪式感与系统运维工具
- **睡眠定时渐弱 + 自动深睡**：定时器最后 30 秒平滑淡出音量，归零后自动暂停并联动触发 S3 深度休眠，防止半夜醒来设备已耗尽电量。
- **纯本地智能动态歌单与轻统计**：基于本地播放计数与时间戳自动生成“最近常听 / 久未重温 / 新导入”，全程离线零联网。
- **存储与缓存管家（SettingsUI 新页）**：可视化汇总 Sonata 缩略图缓存、Kikoeru/Jellyfin 海报与临时音频缓存、日志与 `.bak-*` 旧备份占用，支持分项一键清理释放 FAT32 空间。
- **一键导出脱敏诊断包**：自动收集系统版本、守护进程状态、崩溃日志与关键配置（**强制自动脱敏密码/Token/内网地址**）打包至 SD 卡固定目录，方便反馈排障。
- **安装脚本帧缓冲进度反馈**：在 `shared/scripts/install_bricktodap.sh` 执行期间向屏幕输出清晰阶段进度与提示，告别黑屏盲等重启。

---

## 六、执行路线图与量化验收矩阵

| 阶段 | 聚焦内容 | 预计体量 | 关键涉及路径 | 核心量化验收指标与验证手段 |
| :--- | :--- | :--- | :--- | :--- |
| **Phase 1 (P0)** | 轮询风暴消除、盲操修复、桌面/OSD 加速、脚本去阻塞、字体去重与配置保护 | 3–5 天 | `daemons/{usbaudio,btaudio,powertuner}`、`apps/{bricktodap,gamepad,sonata,dac}`、`shared/scripts/`、`build/build_bundle.sh` | `brickdbg cpu` 空载与接 USB DAC 闲置唤醒率下降 **≥ 60%**；退出应用回桌面耗时 **≤ 300 ms**；熄屏态 `F1/F2` 切歌 100% 响应且不误亮屏；分发包体积减少 **~17 MB**；USB 传歌触发无 UI 冻结 |
| **Phase 2 (P1)** | `brick_ui` 渲染/组件抛光、`brick_audio` 淡入淡出与音量曲线、全应用手感统一 | 5–7 天 | `libs/{brick_ui,brick_audio}`、`apps/{dac,gamepad,settings_ui}` | 长文本列表渲染无 $O(N^2)$ 卡顿，动画帧零多余 `TTF_RenderUTF8`；切歌/暂停/Seek 零爆音（PCM 采样波形验证）；8 应用长按连发一致；DAC 闲置 CPU 显著下降且支持自动息屏 |
| **Phase 3 (P2)** | Sonata 万级曲库/长歌词滚动、Kikoeru/Jellyfin 传输层 Keep-Alive/gzip/抗弱网 | 7–10 天 | `apps/sonata/`、`apps/kikoeru/`、`apps/jellyfin/` | 模拟 5,000+ 曲库 Sonata **1 s 内可交互启动**、中文首字母跳转可用、长句双语歌词完整滚动；HTTP 连续请求复用 TCP 连接（延迟显著下降），弱网断流自动续播，Jellyfin 转码 500 提示清晰并可一键直连重试；相关主机单测全绿 |
| **Phase 4 (P3)** | 开机即听、悬浮快捷面板、LED/Fn 场景、手机伴侣、蓝牙电量与运维管家 | 按需迭代 | `brick_osd`、`bricktodap`、`settings_ui`、`btaudio`、`sonata` | 每一项独立成小 PR，实机真机验证（`brickdbg shot` 截图 + 功耗对比 + `<= GLIBC_2.27` 与零 `libasound` 校验） |

---

## 七、落地纪律备忘

1. **先备份再验证**：所有设备端脚本/二进制部署均通过 `brickdbg put` 原子替换并保留原备份，测试使用临时副本，不碰用户真实曲库与配置。
2. **严守跨库分层**：UI/桌面/守护进程严禁新增 `libasound` 依赖；交叉编译产物必须通过 `verify-glibc`（`<= GLIBC_2.27`）。
3. **脚本格式**：Windows 下所有 `.sh`、配置与源码保存为 **无 BOM UTF-8 + Unix `LF`**。
4. **隐私安全**：任何新增诊断导出、示例配置与文档中不得写入明文密码、令牌或私有内网地址。
5. **度量先行**：P0/P1/P2 每完成一项均先用 `brickdbg cpu`、时间戳日志或主机基准测试记录优化前后对比数据，再进入下一项。
