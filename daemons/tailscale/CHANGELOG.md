# Changelog

All notable changes to `TailscaleBrick` are documented in this file.

## Monorepo v0.1.3 (2026-12-20)

### Fixed
- 从独立版迁移过来的开机自启（安装器写的 `daemons/tailscale/autostart` 标记）现在在设置里显示为「开」，并且可以关闭；此前界面显示「关」但仍然自启。

## [Monorepo v0.1.0 – v0.1.1] - 2026-12-19

> 自 BrickToDAP monorepo `f9a46bf` 重组后随覆盖包发布；整合级变更记录以根 `README.md` 版本记录为准。

### Added & Changed
- **并入统一设置（`1a19342`）**：Tailscale 页整合进 `SettingsUI`（Page 1），独立 UI 二进制保留。
- **LAN 旁路与自启门控（`3c57eea`）**：`ip rule pref 5200` 本地 WLAN 回环防劫持；开机自启按配置门控。
- **审计修复（`7b2e507`）**：P0/P1/P2 竞态、FD/RAM 泄漏与功耗修正。
- **深度休眠配合（`20f09b5` 经 `deep_sleep.sh`）**：记录休眠前隧道状态，原本连通则唤醒后执行 `up` 而非仅 `start`。

---

## [v1.0.0] - 2026-11-26

### Added
- **Initial Native Tailscale Manager for Trimui Brick (`TG3040`)**:
  - Built native C99 + SDL2 + SDL2_ttf UI (`1024x768`) reusing the verified Trimui Brick platform and UI graphics foundation (`src/platform.h/c`, `src/ui_gfx.h/c`).
  - Integrated background daemon controller (`src/ts_ctrl.h/c` and POSIX `pkg/scripts/daemon.sh`) keeping `tailscaled` running in the background after returning to `MainUI`.
  - Bundled Mozilla `pkg/certs/cacert.pem` for TLS verification on Stock OS and implemented Kernel TUN mode (`--tun=tailscale0`, `tailscale up --netfilter-mode=off`) with automatic fallback to `userspace-networking`.
  - Implemented 3 gamepad tabs (`状态控制`, `节点列表`, `日志配置`): Connect/Disconnect, Stop Daemon, Built-in C99 QR Code generator (`src/qrcode.h/c`) for phone `AuthURL` login, Boot Autostart (`/mnt/SDCARD/System/starts/tailscale_boot.sh`), Subnet Routes, Tailscale DNS, Background Exit, Logout, live peer list + Ping latency test, and `/tmp/tailscaled.log` viewer.
  - Added unattended login support via `config.ini`, `authkey.txt`, and `loginserver.txt`.
  - Added standard Docker cross-build script (`docker-build.sh`), env-configured remote build/SSH deployment helper scripts (`scripts/`), and 4 host unit tests (`src/test_ts.c`).

### Fixed & Changed
- **LED Coexistence (`src/main.c`, `pkg/launch.sh`, `src/platform.c`)**:
  - Removed unnecessary RGB LED takeover (`platform_led_*`) and `led_daemon.sh` pause/resume calls from `TailscaleBrick` so Tailscale UI never interferes with BrickTools or other apps' LED control.
  - Synced `src/platform.c` with the `anim_frames_enable=0` + 6-zone LED fix so the shared platform module stays bug-free.
