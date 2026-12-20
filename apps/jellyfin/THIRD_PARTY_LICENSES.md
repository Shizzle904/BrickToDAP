# Licensing & Third-Party Notices

> 本清单沿用独立项目时期的版本；其中列出的部分旧源码、构建脚本与 `README.md` 在并入 BrickToDAP 时已移除。
>
 This list dates from the standalone project; some files it names were removed in the BrickToDAP monorepo.

## Project License Scope

Original source code (`src/main.c`, `src/ui_gfx.*`, `src/platform.*`, `src/http.*`, `src/jellyfin.*`, `src/vplayer.*`, `src/shader.*`, `src/download.*`, `src/test_api.c`), build scripts (`Makefile`, `docker-build.sh`), launcher and configuration templates (`pkg/launch.sh`, `pkg/config.json`, `pkg/buttons.ini`, `pkg/config.ini.example`), icons (`pkg/icon.png`), and documentation (`README.md`, `CHANGELOG.md`) in **JellyfinBrick** are licensed under the **GNU General Public License v3.0 or later (GNU GPL-3.0-or-later)**. See [LICENSE](LICENSE) for the full license text.

Third-party libraries, bundled shaders, upstream protocol references, toolchain containers, and bundled external runtime binaries remain under their respective licenses as listed below.

---

## Third-Party Libraries & Components

### 1. cJSON (v1.7.19)
- **Files**: `src/cJSON.c`, `src/cJSON.h`
- **Upstream**: https://github.com/DaveGamble/cJSON
- **License**: MIT License (Copyright (c) 2009-2017 Dave Gamble and cJSON contributors)

### 2. stb_image (v2.34)
- **Files**: `src/stb_image.h`
- **Upstream**: https://github.com/nothings/stb
- **License**: Dual-licensed under MIT License (Copyright (c) 2017 Sean Barrett) or Public Domain (The Unlicense)

### 3. SDL2 & SDL2_ttf
- **Usage**: Linked dynamically against target system libraries on Trimui Brick Stock OS (`/usr/trimui/lib` / sysroot)
- **Upstream**: https://www.libsdl.org/
- **License**: zlib License

### 4. OpenGL ES 2.0 (`libGLESv2`)
- **Usage**: Linked dynamically against target system GPU graphics libraries (`/usr/lib64/libGLESv2.so.2`) for hardware-accelerated YUV-to-RGB conversion and multi-pass RetroArch GLSL post-processing.

### 5. FFmpeg (Bundled in GitHub Release `JellyfinBrick_v1.2.0.zip`)
- **Usage**: Invoked at runtime as an external subprocess (`./bin/ffmpeg`, or fallback `/mnt/SDCARD/Apps/Kikoeru/bin/ffmpeg` / `/mnt/SDCARD/Apps/Vibe/bin/ffmpeg`) for online HLS / local media decoding to `YUV420p` video + `44.1 kHz` stereo `S16LE` PCM audio.
- **Bundled Binary**: The GitHub Release archive (`JellyfinBrick_v1.2.0.zip`) **bundles** `Jellyfin/bin/ffmpeg` (`FFmpeg 7.0.2-static` `aarch64` static build from https://johnvansickle.com/ffmpeg/, built with `--enable-gpl --enable-version3 --enable-static`). It is not committed in the Git source tree.
- **License**: GNU General Public License v3.0 or later (**GNU GPL-3.0-or-later**).
- **Corresponding Source (GPLv3 §6 Notice)**:
  - Official FFmpeg 7.0.2 source tarball: https://ffmpeg.org/releases/ffmpeg-7.0.2.tar.xz
  - John Van Sickle static build & corresponding source / build scripts page: https://johnvansickle.com/ffmpeg/
  - Upstream project: https://ffmpeg.org/

### 6. RetroArch GLSL Shaders (`pkg/shaders/`)
- **Upstream**: https://github.com/libretro/glsl-shaders
- **Bundled Presets & Local Adaptations**:
  - `pkg/shaders/shaders/zfast_crt.glsl` — Copyright (C) 2017 Greg Hogan (SoltanGris42), **GNU GPLv2 or later**
  - `pkg/shaders/shaders/zfast_lcd.glsl` — Copyright (C) 2017 Greg Hogan (SoltanGris42), **GNU GPLv2 or later** (modified for GLES2 `vTexCoord` sampling, disabled GBA gamma washout, and `highp` grid coordinate precision)
  - `pkg/shaders/shaders/crt-easymode.glsl` — EasyMode, **GNU GPL**
  - `pkg/shaders/shaders/lcd3x.glsl` — Gigaherz, **Public Domain**
  - `pkg/shaders/shaders/dot.glsl` — Themaister, **Public Domain** (modified with peak-normalized grid brightness)
  - `pkg/shaders/shaders/sharp-shimmerless-scanlines.glsl` — zadpos, **Public Domain** (modified for `highp` pixel/scale coordinate stability and full-resolution sampling)
  - `pkg/shaders/shaders/sharp-shimmerless-curvature-scanlines.glsl` — zadpos, **Public Domain** (modified for full-resolution sampling)

---

## Upstream & Architectural References

- **Jellyfin**: https://jellyfin.org/ — Open-source media server REST API, Quick Connect authentication, HLS / transcoding streaming, and playback reporting.
- **LoveRetro/tg5040-toolchain**: https://github.com/LoveRetro/tg5040-toolchain (`ghcr.io/loveretro/tg5040-toolchain:latest`) — AArch64 cross-compilation Docker toolchain targeting Allwinner A133P (`tg5040` / `tg3040`) Stock OS.
- **S3ggie/MiyooFin**: https://github.com/S3ggie/MiyooFin — Handheld Jellyfin client UX, Quick Connect flow, and subtitle/transcode design reference.
- **zakijss/MiniFin**: https://github.com/zakijss/MiniFin — Handheld Jellyfin library browsing and offline workflow reference.
- **Shizzle904/KikoeruBrick**: https://github.com/Shizzle904/KikoeruBrick — Reference for Trimui Brick Stock OS UI layout, HTTP transport, persistent download queue, and platform integration.
- **Ponjen/Vibe**: https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick — Reference for Trimui Brick SDL2 launcher conventions as well as shared font (`/mnt/SDCARD/Apps/Vibe/fonts/`) and `ffmpeg` (`/mnt/SDCARD/Apps/Vibe/bin/ffmpeg`) fallback paths.
- **hugorosario/BrickTools**: https://github.com/hugorosario/BrickTools — Reference for Stock OS LED daemon (`led_daemon.sh`) and CPU governor (`cpumax_boot.sh`) coexistence.
