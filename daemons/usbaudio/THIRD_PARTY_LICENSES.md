# Third-Party Licenses & Acknowledgments

> 本清单沿用独立项目时期的版本；其中列出的部分旧源码、构建脚本与 `README.md` 在并入 BrickToDAP 时已移除。
>
 This list dates from the standalone project; some files it names were removed in the BrickToDAP monorepo.

## License Scope

The **Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (CC BY-NC-SA 4.0)** license in [`LICENSE`](LICENSE) applies **exclusively to the original `UsbAudioBrick` source code, documentation, scripts, configuration files, and icons** created for this project (`src/main.c`, `src/platform.c`, `src/platform.h`, `src/ui_gfx.c`, `src/ui_gfx.h`, `src/audio_ctrl.c`, `src/audio_ctrl.h`, `src/daemon.c`, `src/eq_dsp.c`, `src/eq_common.h`, `src/pcm_usbeq.c`, `src/preview_audio.c`, `src/preview_audio.h`, `src/test_eq.c`, `pkg/*`, `Makefile`, `docker-build.sh`, `README.md`).

Third-party libraries, headers, toolchains, and algorithmic references included in or dynamically linked by this repository remain under their own respective licenses:

---

## Bundled Third-Party Source Libraries

### 1. cJSON v1.7.19
- **Files**: `src/cJSON.c`, `src/cJSON.h`
- **Copyright**: Copyright (c) 2009-2017 Dave Gamble and cJSON contributors
- **License**: **MIT License**
- **Upstream**: https://github.com/DaveGamble/cJSON

### 2. stb_image v2.34
- **File**: `src/stb_image.h`
- **Author**: Sean Barrett and contributors
- **License**: **Dual-licensed — MIT License / Public Domain (The Unlicense)**
- **Upstream**: https://github.com/nothings/stb

---

## System Dynamic Libraries (Linked at Runtime on Trimui Brick Stock OS)

These libraries are **not** bundled in this repository or release package; the compiled binaries dynamically link against the Stock OS system libraries on the target device.

### 3. SDL2 & SDL2_ttf
- **Usage**: Windowing, 2D rendering, audio preview output, joystick input, and TrueType font rendering (`-lSDL2 -lSDL2_ttf`).
- **License**: **zlib License**
- **Upstream**: https://www.libsdl.org/

### 4. alsa-lib (`libasound`)
- **Usage**: ALSA mixer/control event monitoring (`usbaudio_daemon`) and `snd_pcm_extplug` PCM plugin interface (`libasound_module_pcm_usbeq.so`) via `-lasound`.
- **License**: **GNU Lesser General Public License v2.1 or later (LGPL-2.1-or-later)**
- **Upstream**: https://github.com/alsa-project/alsa-lib

---

## Build-Time Toolchain Container

### 5. LoveRetro/tg5040-toolchain
- **Image**: `ghcr.io/loveretro/tg5040-toolchain:latest`
- **Usage**: Cross-compilation container environment for AArch64 (`tg5040` / Trimui Brick). Not redistributed inside this repository or release binaries.
- **Upstream**: https://github.com/LoveRetro/tg5040-toolchain

---

## Architecture & Algorithm References

### 6. Ponjen/Vibe
- **Repository**: https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick
- **Reference**: UI rendering, Trimui Brick platform input/brightness/CPU handling, and Stock OS app launch structure reference.

### 7. hugorosario/BrickTools
- **Repository**: https://github.com/hugorosario/BrickTools
- **Reference**: Trimui Brick Stock OS system paths, startup scripts (`/mnt/SDCARD/System/starts`), and background service coexistence conventions.

### 8. Robert Bristow-Johnson (RBJ) Audio EQ Cookbook
- **File**: `src/eq_dsp.c`
- **Reference**: Standard biquad filter coefficient formulas (`Peaking EQ`, `Low Shelf`, `High Shelf`) from the *Cookbook formulae for audio EQ biquad filter coefficients*.

### 9. Paul Kellet Pink Noise Filter
- **File**: `src/preview_audio.c`
- **Reference**: Paul Kellet's instrumentation-grade `-3 dB/octave` pink noise filter coefficients (`0.99886`..`0.115926`) used in the built-in 48 kHz audio preview generator.
