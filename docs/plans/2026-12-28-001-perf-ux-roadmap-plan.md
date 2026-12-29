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

> 实施分支 `claude/p1-core`（2026-12-29，已推送 Gitea，待合并）。标记含义：[已完成] 按计划或按用户确认的调整做完；[部分完成] / [未做] 写明缺什么；[原已具备] 核实后发现原代码已有，本次未改。

### [部分完成] P1.1 `libs/brick_ui` 渲染提速与画质抛光

- **[已完成] 字体缓存与换行算法**（`libs/brick_ui/src/bu_font_cache.c`，`e4db6e5`）
  - 文字按白字缓存，绘制时用 `SDL_SetTextureColorMod` 着色；换行改为先按单字宽度估算，接近行宽才整行测量。有主机对照测试。
  - 与原计划不同：透明度仍在缓存键里；没有另建换行布局缓存（换行结果随贴图一起缓存）。
- **[未做] 离屏渲染与画质细节**：`g_frame_tex` 仍在启用毛玻璃时每帧使用；缩略图多级降采样、抗锯齿圆角遮罩、主色提取加权聚类均未改。
- **[部分完成] 通用组件手感**（`libs/brick_ui/src/bu_widgets.c`，`9557016`）
  - 已做：`BuMenu` 与子菜单超高时跟随光标滚动并带细滚动条；软键盘底部功能行左右键按按键跳转（即原“隐形列偏移”）；方向键长按连发统一。
  - [原已具备] 软键盘 `X`/`Y` 快捷操作。[未做] `L1/R1` 移动光标。

### [部分完成] P1.2 `libs/brick_audio` 听感与播放品质抛光

- **[已完成] 淡入淡出**（`libs/brick_audio/include/ba_fade.h`，`7248be8`、`817d196`、`d8bef43`、`5423984`）
  - Sonata / Kikoeru / Jellyfin 的暂停、切歌、Seek、换设备加 10 ms 线性淡变；DSD/DoP 保持位直通。
  - 与原计划不同：线性而非余弦；按用户要求蓝牙输出不淡变（蓝牙延迟盖过效果，且拖慢反应）；验证为主机单测加用户听感，未做硬件波形采样。
- **[已完成，方案已改] 高敏耳机音量**（`hp_balance.h`、`pcm_usbeq.c`、系统设置“均衡器 → 设备与控制”，`8d059c8`、`602dca2`）
  - 按用户决定改为**耳机衰减（0 / -6 / -12 dB）+ 左右平衡（±10 档）**，不接管原厂音量键，不做 40/60 级曲线和护耳上限。
  - 内置、小尾巴、蓝牙都经过 `usbeq` 插件生效；内置声卡仅插耳机时生效；DSD/DoP 原样通过。
  - 实机发现的调节后爆音已修复并经用户确认。
- **[部分完成] 声道平衡与相位**：左右平衡已做（见上）；相位选项和播放器快捷面板入口未做（用户决定只做平衡）。
- **[原已具备，本次未改] ReplayGain**：Sonata 已读取标签增益并带软削波保护；Kikoeru 没有。

### [部分完成] P1.3 全系应用手感与外设界面统一

- **[已完成，范围已缩小] 长按连发一致性**（`9557016`）：方向键统一 260 ms 首延 + 65 ms 周期。按用户决定不改各应用按键功能（保留 `Select` 暗屏开关）。
- **[部分完成] USB DAC 接收器应用**
  - 已做：IR 卷积和风格音效入口（超过 192 kHz 旁路，`46dbd02`）；开关文字区分胆味与均衡器（`43a1d00`）。
  - [原已具备] 主循环已按事件与表头节奏刷新、大号数字贴图已缓存。
  - [不做] 自动息屏防烧屏（用户决定 LCD 不需要）。
  - **未验证：IR 实际试听**（用户暂无 IR 文件，放到 `System/bricktodap/ir/` 后再试）。
- **[部分完成] 蓝牙手柄应用**
  - 已做：DirectInput 预设（任天堂、Xbox 原已有）；已配对列表可滚动（上限仍为 8 台）；电量 15% 以下提示一次（`9557016`、`46dbd02`）。
  - [已撤销] 信号强度显示：本机经典蓝牙的 RSSI 和链路质量从走远到断连都不变化，按实测结果去掉（`f4fb4b1`）。
  - [未做] `Menu` 键归属与覆盖层守护进程的协调。

### [已完成] P1.4 实施中新增（原计划之外）

- 原生 DSD 播放中拔出小尾巴能检测到（`5f348b7`）。
- “全部应用”固定提供 USB 传歌入口（`00db46b`）。
- `keymon` 卡在外部命令或被遗留暂停时自动恢复（`be8d26f`）。**未验证：真机上 `keymon` 真实卡住的场景。**
- Sonata 启动和插拔设备的扫描信息不再写日志（`f4a5edd`）。
- 手柄意外断连后自动回连，约十分钟内重试（`2e8241d`）。
- 修复回连超时触发的内核崩溃重启（Linux 4.9 `l2cap_chan_timeout` 释放后使用，`e33ec3f`）。实机走远测试和 60 次超时/关闭测试未重启，但未做旧写法对照。**长期稳定性待日常使用观察。**
- 遗忘主机前确认，默认选中“取消”（`c8c1556`、`67a4d2e`）。

---
## 四、P2：大曲库（Sonata）与弱网流媒体（Kikoeru / Jellyfin）深度加速

> 已完成只读代码核实与用户范围确认（2026-12-29），待 P1 合并至主线后按下方三批顺序开工。

### P2.1 Sonata 本地播放器

- **[已完成] 启动与增量扫描**（`apps/sonata/src/main.c`、`library/library_scan.c`、`app/app_actions.c`、`screens/scr_browse.c`）
  - 已封装局部 `ScanCtx`，新增 `lib_load_cached()` 启动期零 `stat()` 立即进 UI，`lib_scan_build()` 迁至后台线程非阻塞校验增量变更（支持 `abort_flag` 中止；播放中仅暂存提示，未播放或结束后自动切换）；顶栏与空库页展示非阻塞扫描计数；
  - `cache/library2.tsv` 追加 `#CUE` 映射行，按 `.cue` 的 `(path, mtime, size)` 及音频文件 `(mtime, size)` 命中时跳过 `cue_parse_file()`。
- **[已完成] 封面渲染与 SD 卡写寿命保护**（`apps/sonata/src/ui/art_loader.c`、`libs/brick_audio/src/ir_wav.c`、`screens/scr_sound.c`）
  - 已将圆形遮罩 `make_round_px()` 移入 worker 线程（在圆角裁切前生成）；`update_now_art()` 同专辑同目录切歌直接复用 `now_tex` / `now_round_tex` / `blur_tex`；
  - 缩略图磁盘缓存按 `(父目录, 专辑, 尺寸)` 去重，叠加零冗余重写、64 项像素采样哈希去重、快速翻页跳过落盘（`queue_depth > 6`）、单次启动最多新增 200 文件、≥150 ms 写间隔及高低水位滞回清理节流（≥64 次写入且 ≥300 s）；
  - 新增 `irfx_probe_wav()` 仅解析 WAV `fmt ` / `data` 头，`scr_sound.c` 的 `ir_status()` 改为零 FFT 快探。
- **[已完成] 检索、队列与大列表**（`apps/sonata/src/browse/browse_index.c`、`cjk_initial.h`、`screens/scr_search.c`、`screens/ui_menu.c`、`engine/engine.c`）
  - 引入轻量 **拼音首字母 + 假名折叠映射表**（`cjk_initial.h`，含简/繁/日文假名/全角字符折叠），解决中文/日文曲目全部塌缩进 `*` 桶的问题；
  - `scr_search.c` 支持按“曲目 / 专辑 / 歌手”分组（`L1`/`R1` 切换标签），并支持 **“插播下一首”（`X`）/ “追加到队列”（`Y`）** 而不暴力覆盖当前播放队列；
  - `ui_menu.c` 解除队列 `cap = 2000` 硬截断（改用 `engine_get_queue_all()`），补齐队列内重排（`X`）、移除（`L2`/`SELECT`）、持久化（`queue.cfg`）与另存为歌单（`Y`）。
- **[已完成] 歌词体验升级（已清掉 `docs/TODO.md`）**（`apps/sonata/src/lyrics.c`、`library/big5_enc_table.h`、`ui/lyric_layout.c`、`ui/ui_gfx.c`、`screens/skin_now.c`、`screens/scr_now.c`）
  - 已实现单线程异步歌词加载（`lyrics_async_*`，支持代际取消与 wake 回调），消除切歌同步阻塞；补齐 UTF-8 / UTF-8 BOM / UTF-16 LE+BE / GBK / Shift-JIS / Big5 零依赖自动编码探测；
  - 新增 `lyric_overflows()` / `lyric_compact_plan()` 与 `draw_text_marquee_box()` / `draw_text_lines_marquee()`（`MARQUEE_SLOTS` 增至 8），为经典及全部皮肤超宽当前句/译文补齐平滑横向滚动，并微调磁带（VFD `92 px`）与花信双语垂直空间。

### [已完成] P2.2 Kikoeru & Jellyfin 传输层重构（`http.c`）

- **现状核实**：`apps/jellyfin/src/http.c` 已具备 `g_http_abort`（L48）、2× 指数扩容（L493）、206 `Content-Range` 校验（L1815）与 `303`/interim `1xx` 处理；`apps/kikoeru/src/http.c` 缺少这些项，且 `sr_fill()`（L391）仍是精确 `realloc(sr->buf, sr->len + n)`。双端均硬编码 `Connection: close`，均未启用 `gzip`，下载 `fopen` 默认 4 KB 缓冲直写 FAT32，且跨域重定向链 `A → B → A` 未恢复原始认证头。
- **待改项**：
  1. 双端实现轻量 **同源 HTTP/1.1 Keep-Alive 连接复用池**（含失效自动重连，`#31` T01）；
  2. 将 `g_http_abort` + **全阶段总 Deadline（`#31` T04）**、2× 指数扩容（`#31` T02）、**206 `Content-Range` 起点校验（`#24`）**，以及 **`303 See Other` 重定向与最多 8 次 interim `1xx` 响应处理（`#26`）** 同步补齐至 `kikoeru/src/http.c`；
  3. 双端接入系统已链接的 `zlib` 支持 `Accept-Encoding: gzip` 解压（`#31` T03）；
  4. 下载落盘使用 `setvbuf` 设 256 KB 缓冲合并写 FAT32，降低小块写放大（`#31` T05）；
  5. **跨域重定向恢复原始认证头（`#28`）**：双端 `http.c` 在 `A → B → A` 跨域重定向链中保存原始 origin 与初始认证头/Token，跨域时剥离、回到原 origin 时恢复。
- **已搁置（用户确认）**：`https://`（TLS）支持暂缓（当前双端均未配置 HTTPS）。

### P2.3 Kikoeru 流媒体、下载与专属体验

- **[已完成] 弱网流媒体修复**（`apps/kikoeru/src/engine.c`、`stream_policy.h`、`http.{h,c}`）
  - **已修复半路断流假 EOF 真 Bug**：`engine.c` 记录 `decoded_frames` 与 `out_resume_sec`，经 `kikoeru_classify_stream_exit()` 区分正常 EOF 与可恢复断流（`-2`），带当前已播时间戳按 `1 s / 2 s / 4 s` 退避自动续播（`#31` S02）；
  - ffmpeg 拉流已补齐 `-rw_timeout 10000000`（10 s，`#31` S01）；
  - `http.c` 新增线程级 `http_set_thread_abort_ptr()` + `engine.c` 原子 `cache_cancel`，取消预取线程可快速中断退出（`#31` S04）；
  - **预取缓存池保留当前曲目索引（`#31` S03）**：`kikoeru_prefetch_candidates()` 优先预取下一首并保留当前曲目索引，避免同曲回退或重放时重复拉流。
- **[已完成] 下载队列优化**（`apps/kikoeru/src/download.c`）
  - 已将 `dl_init()` 内的同步 `scan_all_works_internal(1)` 迁入后台线程 `dl_worker_fn()`（`#31` S08）；
  - worker 按服务器地址与用户名 Token 门控就绪态，并通过 `dl_set_token()` 广播唤醒（离线态暂停队列，`#31` S05）；
  - 可重试 HTTP 错误（`0/408/429/5xx`）按 `{2, 5, 15} s` 指数退避重试（`#31` S06），元数据落盘按 ≥8 曲 / ≥5000 ms / 任务结束合并节流（`#31` S07）；
  - **已修复下载队列压缩后运行中任务下标失效（`#25`）**：`run_single_job(int job_id)` 与 `ProgressCtx.job_id` 改为经 `find_job_idx_by_id_locked()` 按稳定 `job_id` 查找槽位，防止数组前移后写错槽位。
- **[已完成] 交互增强与主封面缓存（含 SD 卡寿命保护）**（`apps/kikoeru/src/main.c`、`kikoeru.{h,c}`、`download.{h,c}`、`kik_skin.inc`）
  - 新增 **关键词 / RJ 号 / 社团 / 声优标签搜索**（支持 `/api/work/<id>` 回退与独立软键盘 `draw_search_kbd()`）、**本地工作目录外挂 `.lrc/.vtt` 字幕自动识别**、**±10 s / ±30 s 快捷跳转**；
  - 主封面启用 `KCM1` zlib 压缩磁盘缓存并加入 SD 卡读写与寿命保护限制（`<= 400x300`、单文件上限 384 KB、零重写、`q_depth <= 2`、单次启动最多 120 写、≥250 ms 间隔、双水位滞回清理与 `≥24 写 && ≥300 s` 节流）。
- **不做项（用户确认）**：跳过 **A-B 复读** 与 **倍速播放**。

### P2.4 Jellyfin 诊断透明化与多服务器切换

- **[已完成] 报错可读化与一键原画直连兜底**（`apps/jellyfin/src/vplayer.c`、`vplayer_err.h`、`main.c`）
  - 已改由 `vplayer_parse_ffmpeg_err_text()` 扫描最多 4096 B 的 stderr，跳过通用 `"Error opening input"` 行并提取 HTTP 4xx/5xx、网络不可达、超时/I/O 与编码错误，转为清晰中文提示；
  - 非本地且非直连模式播放失败时，错误页提示 `"按 A 切换原画直连重试 · 按 B 返回"`，按 `A` 触发 DirectPlay 重试。
- **[已完成] 通用多服务器 IP 快切**（`apps/jellyfin/src/jellyfin.{h,c}`、`main.c`）
  - 扩展 `JfConfig` 支持最多 `6` 组服务器地址（`server=` + `server2=`..`server6=`/`alt_server=` 去重兼容，向下兼容局域网与 Tailscale Subnet Router 子网直通源地址）；
  - 登录页展示 `[i/N]` 并支持 `LEFT`/`RIGHT` 切换、失败时 `L1`/`R1` 切换重试；全局菜单在多服务器时提供 `MI_SERVER` 快切。
- **[已完成] 离线缓存清理**（`apps/jellyfin/src/cache_mgr.h`、`main.c`）：系统菜单新增「缓存与存储管理」子菜单，实时统计海报缓存、离线视频、临时/残留文件与存储卡剩余空间，支持一键清空海报缓存及清理临时残留文件（下载进行中自动禁用防误删）。
- **不做项（用户确认）**：跳过 **倍速播放** 与 **跳过片头**。
- **备忘**：`#29` 附带发现的直连音轨/字幕选择与 720p 档非标准尺寸已记入待办备忘；Cedar 硬解方案（`#29`/`#30`）归入 P3.7 独立专项。

### [已完成] P2.5 蓝牙音频音量控制与启动回连止血（`#23`）

- **关联**：对应 P1 遗留观察项“Kikoeru 蓝牙音量偶发调不动”与 Gitea `#23`（均指向 `daemons/btaudio/src/daemon.c`）。
- **待改项**：
  - `alsa_mx_find_a2dp_elem()` 与 `apply_bt_volume_to_pcm()` 改为按当前 `pcm_path`/耳机 MAC 匹配 mixer control，不再盲选第一个 A2DP control；
  - `apply_bt_volume_to_pcm()` 返回成功/失败结果，仅在写入成功时调用 `bt_vol_wrote()`，避免静默吞错；
  - `alsa_mx_get_vol()` 在 mixer 未打开时补充 `bluealsa-cli` 读回兜底；
  - 启动回连增加 BlueALSA/hook 就绪等待与有限次退避重试（替代单次 `max_attempts=1`）。
- **边界备注**：多耳机无缝快切与电量显示仍归 P3.5；蓝牙 Sink 接收模式绝对音量属 `#9` 已知缺口，另行区分。

### P2 分批实施顺序（待 P1 合并后执行）

1. **[已完成] 第一批（传输层 & 弱网止血 + Jellyfin 诊断与多服务器 + 蓝牙音量/回连止血）**：Batch 1A（`8a4cd88`）完成双端 `http.c` Keep-Alive / `gzip` / 256 KB 缓冲 / 跨域认证头恢复（`#28`）+ Kikoeru 补齐 `abort` 与总 Deadline（`#31` T04）/ 2× 扩容 / 206 `Content-Range` 校验（`#24`）/ `303` 与 interim `1xx` 处理（`#26`）+ `daemons/btaudio/src/daemon.c` 音量控制与启动回连止血（`#23`）；Batch 1B 完成 Kikoeru `engine.c` 断流续播 / `-rw_timeout` / 异步取消预取 / 预取池保留当前曲目（`#31` S01–S04）+ `download.c` 后台扫盘 / 等登录 / 退避重试 / 合并落盘 / 按 `job_id` 修复压缩下标失效（`#25`、`#31` S05–S08）+ Jellyfin 关键错误解析、一键直连重试与多服务器 IP 快切。
2. **[已完成] 第二批（Sonata 大曲库与歌词体验）**：先读索引秒开 UI + 后台增量扫描 + CUE `mtime+size` 缓存；圆角移入 worker、同专辑复用纹理、按专辑/像素哈希去重缩略图（含 SD 卡寿命保护）、WAV 头快探；歌词异步加载 + 多编码探测（UTF-8/UTF-16/GBK/Shift-JIS/Big5）+ 长句跑马灯与磁带/花信紧凑皮肤双语排版（已清掉 `docs/TODO.md`）。
3. **[已完成] 第三批（Sonata 检索/队列 + Kikoeru 增强 + Jellyfin 缓存清理）**：Sonata 拼音首字母/假名跳转、分组搜索与插播/追加、解除 2000 队列截断与重排持久化；Kikoeru 关键词/RJ 号搜索、外挂字幕、±10/30 s 跳转与带 SD 卡寿命保护的主封面缓存；Jellyfin 缓存清理入口。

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
- 连接意外中断时启用短周期智能退避重连，避免无休止高频扫描耗电（与 `#23` 后续非手动断连长期退避策略及多副耳机真机覆盖归并推进）。

### P3.6 听音仪式感与系统运维工具
- **睡眠定时渐弱 + 自动深睡**：定时器最后 30 秒平滑淡出音量，归零后自动暂停并联动触发 S3 深度休眠，防止半夜醒来设备已耗尽电量。
- **纯本地智能动态歌单与轻统计**：基于本地播放计数与时间戳自动生成“最近常听 / 久未重温 / 新导入”，全程离线零联网。
- **存储与缓存管家（SettingsUI 新页）**：可视化汇总 Sonata 缩略图缓存、Kikoeru/Jellyfin 海报与临时音频缓存、日志与 `.bak-*` 旧备份占用，支持分项一键清理释放 FAT32 空间。
- **一键导出脱敏诊断包**：自动收集系统版本、守护进程状态、崩溃日志与关键配置（**强制自动脱敏密码/Token/内网地址**）打包至 SD 卡固定目录，方便反馈排障。
- **安装脚本帧缓冲进度反馈**：在 `shared/scripts/install_bricktodap.sh` 执行期间向屏幕输出清晰阶段进度与提示，告别黑屏盲等重启。

### P3.7 Jellyfin Cedar 硬件解码探索（`#29` / `#30`）
- 分阶段路径：真机 FFmpeg/Cedar/V4L2 与 vendor library 能力探测 → 补齐 `JfItem` 视频 codec/profile/pixel format 元数据（含离线 `meta.json` 持久化）→ Cedar H.264 硬件解码接入 + 强制保留软件解码 fallback → 许可梳理与真机 CPU/丢帧/音画同步验收（HEVC/10-bit/AV1/零拷贝后置）。

---

## 六、执行路线图与量化验收矩阵

| 阶段 | 聚焦内容 | 预计体量 | 关键涉及路径 | 核心量化验收指标与验证手段 |
| :--- | :--- | :--- | :--- | :--- |
| **Phase 1 (P0)** | 轮询风暴消除、盲操修复、桌面/OSD 加速、脚本去阻塞、字体去重与配置保护 | 3–5 天 | `daemons/{usbaudio,btaudio,powertuner}`、`apps/{bricktodap,gamepad,sonata,dac}`、`shared/scripts/`、`build/build_bundle.sh` | `brickdbg cpu` 空载与接 USB DAC 闲置唤醒率下降 **≥ 60%**；退出应用回桌面耗时 **≤ 300 ms**；熄屏态 `F1/F2` 切歌 100% 响应且不误亮屏；分发包体积减少 **~17 MB**；USB 传歌触发无 UI 冻结 |
| **Phase 2 (P1)** [部分完成，见第三节] | `brick_ui` 渲染/组件抛光、`brick_audio` 淡入淡出与音量曲线、全应用手感统一 | 5–7 天 | `libs/{brick_ui,brick_audio}`、`apps/{dac,gamepad,settings_ui}` | 原目标：长文本列表无 $O(N^2)$ 卡顿、动画帧零多余渲染、零爆音、长按连发一致、DAC 闲置 CPU 下降并自动息屏。实际验收：换行与缓存主机单测通过；淡变主机单测加用户听感（未做波形采样）；长按连发已统一；DAC 闲置 CPU 未做改前改后对比，自动息屏不做 |
| **Phase 3 (P2)** | Sonata 后台扫描/长歌词滚动/检索队列，Kikoeru/Jellyfin Keep-Alive/gzip/断流续播/诊断与多服务器 IP（不含 A-B/倍速/HTTPS/跳过片头） | 7–10 天 | `apps/sonata/`、`apps/kikoeru/`、`apps/jellyfin/` | Sonata 先读索引 **1 s 内可交互启动**、中文首字母跳转可用、长句双语歌词完整滚动；HTTP 连续请求复用 TCP 连接，Kikoeru 断流按精确时间戳续播且主封面缓存具备防抖与滞回淘汰（护 SD 卡寿命）；Jellyfin 转码 500 提示清晰并可一键直连重试、支持多服务器 IP（兼容 Tailscale 子网直通地址）切换；主机单测全绿 |
| **Phase 4 (P3)** | 开机即听、悬浮快捷面板、LED/Fn 场景、手机伴侣、蓝牙电量与运维管家 | 按需迭代 | `brick_osd`、`bricktodap`、`settings_ui`、`btaudio`、`sonata` | 每一项独立成小 PR，实机真机验证（`brickdbg shot` 截图 + 功耗对比 + `<= GLIBC_2.27` 与零 `libasound` 校验） |

---

## 七、落地纪律备忘

1. **先备份再验证**：所有设备端脚本/二进制部署均通过 `brickdbg put` 原子替换并保留原备份，测试使用临时副本，不碰用户真实曲库与配置。
2. **严守跨库分层**：UI/桌面/守护进程严禁新增 `libasound` 依赖；交叉编译产物必须通过 `verify-glibc`（`<= GLIBC_2.27`）。
3. **脚本格式**：Windows 下所有 `.sh`、配置与源码保存为 **无 BOM UTF-8 + Unix `LF`**。
4. **隐私安全**：任何新增诊断导出、示例配置与文档中不得写入明文密码、令牌或私有内网地址。
5. **度量先行**：P0/P1/P2 每完成一项均先用 `brickdbg cpu`、时间戳日志或主机基准测试记录优化前后对比数据，再进入下一项。
6. **部署提醒（P1 合并后 / P2 完成人工验收时必须提醒）**：因关机/重启优雅停进程与干净卸载 `/mnt/SDCARD` 改动（本地提交 `5667801`）同时涉及内置 eMMC 上的 `/usr/trimui/bin/MainUI` 包装脚本（`/tmp/bricktodap_shutting_down` 防重启守卫）和静态链接 `libbrick_platform.a` 的各应用二进制（`bricktodap`、`sonata`、`kikoeru`、`jellyfin`、`settings_ui`、`gamepad`、`dac`、`bootboost`），在合并 `claude/p1-core` 以及完成 P2 部署人工验收时，须提醒用户**重新执行一次 `/mnt/SDCARD/System/bricktodap/scripts/install_bricktodap.sh`**（或原子更新 `/usr/trimui/bin/MainUI`）并同步推送上述重建二进制；验收时检查下次开机无 `Volume was not properly unmounted` 警告，并用 `brickdbg cpu` 复测 `gamepad` 待连接状态唤醒率。
   - 补充（2026-12-29）：掌机当前安装的 P1 程序由 `claude/p1-core` 构建，**不含 `5667801`**，合并后需重新构建并部署。
