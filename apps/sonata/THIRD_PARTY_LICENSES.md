# Third-Party Licenses & Attributions

> 本清单沿用独立项目时期的版本；其中列出的部分旧源码、构建脚本与 `README.md` 在并入 BrickToDAP 时已移除。
>
 This list dates from the standalone project; some files it names were removed in the BrickToDAP monorepo.

`SonataBrick` is a fork of [Vibe: A Vibecoded Music Player for the TrimUI Brick](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick) by Ponjen, licensed under the **GNU General Public License v3.0 (GPL-3.0)**.

## Bundled / Linked Third-Party Components

1. **Vibe (Upstream Base)**
   - Source: https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick
   - License: GPL-3.0 (see `LICENSE`)

2. **cJSON** (`src/cJSON.h`, `src/cJSON.c`)
   - Copyright (c) 2009-2017 Dave Gamble and cJSON contributors
   - License: MIT License

3. **FFmpeg** (`libavformat`, `libavcodec`, `libswresample`, `libswscale`, `libavutil`)
   - Source: https://ffmpeg.org/
   - License: LGPL-2.1+ / GPL-2.0+

4. **zlib**
   - Source: https://zlib.net/
   - License: zlib License

5. **SDL2 & SDL2_ttf** (dynamically linked against TrimUI Stock OS system libraries)
   - Source: https://www.libsdl.org/
   - License: zlib License

6. **Noto Sans CJK** (optional runtime font resource)
   - Source: https://github.com/notofonts/noto-cjk
   - License: SIL Open Font License 1.1 (OFL-1.1)

7. **Glow H2 1.3 DSP core** (`libs/brick_audio/src/tube_h2.c`, `libs/brick_audio/include/tube_h2.h`; host test `tests/test_tube.c`)
   - Source: Glow H2 1.3 source package (Windows VST2 for Equalizer APO), written by a friend of the
     BrickToDAP maintainer and not yet publicly released; ported with the maintainer's agreement.
     Ported parts: `render()` signal chain from `Glow.c`, `match.h` loudness matcher, `taps.h`
     half-band coefficients, `analysis.h` presets / harmonic probe (tests only). The VST2 shell,
     editor and Win32 UI were not ported.
   - License: **GPL-3.0**, the same as Sonata (see `LICENSE`). The source package carries no license
     notice; GPL-3.0 has since been confirmed (recorded by the BrickToDAP maintainer, 2026-12-20).
     It replaces the AGPL-3.0 terms applied provisionally up to and including the v0.1.2 tag.
