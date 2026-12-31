# Changelog

All notable changes to `JellyfinBrick` are documented in this file.

## Monorepo v0.2.0 (2026-12-31)

> Full release summary: [`../../CHANGELOG.md`](../../CHANGELOG.md).

### Added
- **Allwinner Cedar hardware decode**: hybrid MPEG-TS pipeline (`dlopen` `/usr/lib/libvdecoder.so` & `libMemAdapter.so`) for H.264 / HEVC 8-bit 4:2:0 with hardware downscale (~9.7×–13.3× lower CPU at 1080p) and automatic seamless software fallback.
- `aarch64` NEON 4K 2× downscale, VSync + monotonic A/V PLL pacing (60 Hz), Seek/resume & Bluetooth latency sync, non-default audio track mapping, and high-bitrate/unsupported-codec DirectPlay warning.
- Multi-server quick switch, offline cache management, and `SIGTERM` abort checkpoints.

### Fixed
- Unified HTTP stack (`libs/brick_http`), fully asynchronous login & Quick Connect flow with in-flight guard, HLS `sd=0` full-resolution decode fix, and `session.ini` mode `0600`.

## Monorepo v0.1.6 (2026-12-26)

### Added
- 下载队列写入 `queue.json`（不含账号和令牌），登录后自动继续；直接下载从断点续传，转码下载从头开始。失败记录最多保留 16 条；队列不记录服务器地址。Jellyfin 的下载还没有在掌机上测过。

## Monorepo v0.1.5 (2026-12-25)

### Added
- 打开、退出和进出系统设置时有过渡画面（由 `brick_osd` 绘制）。

### Fixed
- 播过小尺寸画面后再播大尺寸画面时闪退。

## Monorepo v0.1.3 (2026-12-20)

### Fixed
- 断电或强杀遗留的转码半成品不再永久占用空间：转码临时文件改为 `video.mp4.tpart`，下次启动时删除。直接下载的 `.part` 照旧保留用于续传。

## [Monorepo v0.1.0 – v0.1.1] - 2026-12-19

> 自 BrickToDAP monorepo `f9a46bf` 重组后随覆盖包发布；整合级变更记录以根 `README.md` 版本记录为准。

### Added & Changed
- **桌面集成（`915d9b5`、`39fe494`）**：`BuMenu` 规范化、`MENU` 键开关菜单、`B` 键退出桌面、电源键 IPC 路由；统一 EQ/蓝牙/路由/电源快捷子菜单。
- **主题 v2（`baa583e`）**：跟随全局配色（布局皮肤尚未支持——已知问题，后续更新）。
- **功耗与稳定性补丁（`20f09b5`）**：主循环空闲等待分档（暂停画面 50ms / 空闲列表 60ms，按键即时唤醒）。

---

## [v1.2.0] - 2026-11-28

### Added & Changed
- **Offline Series Folder Grouping (`src/main.c`, `src/download.c`)**:
  - Multi-episode series cached offline are now grouped under a single Series folder card in the `离线` tab with episode count badges, series cover thumbnails, an episode sub-list screen (`SCR_EPISODES`), and double-press `X` confirmation (within 4 seconds) to delete an entire cached series or single `X` to delete an individual episode.
- **Resolution-Independent Shader Virtual Grid & GLSL Fixes (`src/shader.c`, `pkg/shaders/shaders/*.glsl`)**:
  - Updated `shader_render_yuv_gles()` to keep full decoded `src_w × src_h` video resolution in `g_orig_tex` while passing a floating-point `3×` virtual grid (`dst_w / 3.0f × dst_h / 3.0f`, clamped to `[160×120, src_w×src_h]`) to RetroArch GLSL passes so LCD/CRT/scanline cell sizes remain consistent across 480p, 540p, 720p, and 1080p sources.
  - Updated `zfast_lcd.glsl` to use `highp` (`GL_FRAGMENT_PRECISION_HIGH` aware) for `COMPAT_PRECISION` so `texcoordInPixels` does not suffer FP16 quantization steps or irregular vertical bands across the `1024px` display.
  - Peak-normalized `dot.glsl` output luminance and updated `sharp-shimmerless-scanlines.glsl` / `sharp-shimmerless-curvature-scanlines.glsl` for full-resolution sampling and `highp` scale stability.
- **Documentation & Licensing (`README.md`, `THIRD_PARTY_LICENSES.md`, `CHANGELOG.md`)**:
  - Added full user documentation, button mapping tables verified against `src/main.c`, custom shader notes, build guide, and complete third-party / GPLv3 §6 disclosures.

### Fixed
- **BT.709 Limited-Range Color Conversion (`src/vplayer.c`)**:
  - Fixed washed-out blacks, clipped highlights, and dull contrast when decoding HD/anime `YUV420p` streams by switching the software YUV→RGB conversion table in `vplayer.c` to BT.709 limited-range coefficients.

## [v1.1.0] - 2026-11-27

### Added & Optimized
- **Server-Capped Transcode Direct Download (`src/jellyfin.c`, `src/download.c`, `src/main.c`)**:
  - Added `jf_effective_transcode_bitrates()` capping server transcode download bitrate at `85%` of source stream bitrate so low-bitrate HEVC/AV1 videos do not inflate after H.264 transcoding.
  - Added unique `PlaySessionId` per transcode download and automatic `DELETE /Videos/ActiveEncodings` cleanup (`jf_stop_active_encoding()`) on completion or cancellation.
  - Removed slow device-side `faststart_remux()` in favor of atomic streamed output and `1×` disk space preflight checks; added queue UI estimation labels.
- **Performance & Battery Improvements**:
  - Replaced fixed `SDL_Delay(16)` with event-driven main loop redraws, zero-draw headless playback during `SELECT` screen-off (`vplayer_tick_headless()`), smaller lock-free pointer-swapped `VP_VRING_N` (16), static GLES2 VBO + cached uniform locations + Pass 0 same-frame reuse in `shader.c`, 8-way set-associative font glyph cache in `ui_gfx.c`, and cached sysfs polling in `platform.c`.

### Security & Stability
- Hardened URL/header sanitization, CRLF guards, IPv6 host parsing, cross-origin `Authorization` stripping, `206 Content-Range` validation, `0600` atomic `session.ini` writes, `stb_image` dimension bounds (`4096×4096`), path traversal checks in `download.c` / `shader.c`, removal of `buttons.ini` shell execution, `CLOCK_MONOTONIC` pthread condvars, `pipe2(O_CLOEXEC)` child process cleanup, and `-D_FORTIFY_SOURCE=2 -fstack-protector-strong -Werror=format-security`.

## [v1.0.0] - 2026-11-27

### Added
- Initial release of `JellyfinBrick` for Trimui Brick (`TG3040` / Allwinner A133P Stock OS).
- Quick Connect 6-digit login, `config.ini` auto-login, 5-tab media browser, `vplayer` FFmpeg/SDL2 playback engine, OpenGL ES 2.0 RetroArch GLSL shader pipeline, offline download queue, and Stock OS `/dev/disp` safe screen-off + 5-level CPU governor integration.
