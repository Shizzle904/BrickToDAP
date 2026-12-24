# Third-party components

What BrickToDAP links, bundles in the release overlay, or ports. Project licensing is in [`LICENSE.md`](LICENSE.md).

## Binaries in the release overlay

| Component | Where | License | Source |
| :--- | :--- | :--- | :--- |
| FFmpeg 7.0.2 static build by John Van Sickle (built with `--enable-gpl --enable-version3`) | `Apps/Kikoeru/bin/ffmpeg` | GPL-3.0-or-later (`LICENSES/GPL-3.0.txt`) | <https://johnvansickle.com/ffmpeg/> (build and source links), <https://ffmpeg.org/releases/ffmpeg-7.0.2.tar.xz> |
| `usb_f_uac2.ko`, a Linux 4.9 USB gadget module derived from `f_uac2.c` | `Apps/BrickDAC/` | GPL-2.0-or-later (`LICENSES/GPL-3.0.txt` covers the "or later" option) | `kernel/uac2_sink/` in this repository; built against <https://cdn.kernel.org/pub/linux/kernel/v4.x/linux-4.9.191.tar.xz> |
| Tailscale `tailscale` / `tailscaled` | `System/bricktodap/daemons/tailscale/bin/` | BSD-3-Clause (below) | <https://github.com/tailscale/tailscale> |
| BlueALSA (`bluealsa-hd`, `bluealsa-cli`, ALSA modules) | `System/bricktodap/daemons/btaudio/` | MIT (below) | <https://github.com/arkq/bluez-alsa> |
| libldac | `.../btaudio/lib/libldacBT_*` | Apache-2.0 (`LICENSES/Apache-2.0.txt`) | <https://android.googlesource.com/platform/external/libldac>, <https://github.com/EHfive/ldacBT> |
| libopenaptx | `.../btaudio/lib/libopenaptx.so*` | LGPL-2.1-or-later (`LICENSES/LGPL-2.1.txt`) | <https://github.com/pali/libopenaptx> |

`bluealsa-hd` loads the system's `libfdk-aac` at run time for AAC; it is not shipped here.

## Statically linked into the applications

| Component | License | Source |
| :--- | :--- | :--- |
| FFmpeg 6.1.1 libraries (audio decoders only, LGPL configuration) | LGPL-2.1-or-later (`LICENSES/LGPL-2.1.txt`) | <https://ffmpeg.org/releases/>; build options in `build/build_deps.sh` |
| libsoxr 0.1.3 | LGPL-2.1-or-later (`LICENSES/LGPL-2.1.txt`) | <https://github.com/chirlu/soxr> |
| r8brain-free-src | MIT, Copyright (c) 2013-2026 Aleksey Vaneev | <https://github.com/avaneev/r8brain-free-src> |
| PFFFT, as shipped with r8brain-free-src: double precision for r8brain, single precision for the IR convolver and the 65K / 131K filters | FFTPACK license (BSD-like, below) | <https://github.com/avaneev/r8brain-free-src/tree/master/fft>, original: <https://bitbucket.org/jpommier/pffft> |
| zlib 1.3.1 | zlib License | <https://zlib.net/> |
| cJSON | MIT, Copyright (c) 2009-2017 Dave Gamble and cJSON contributors | <https://github.com/DaveGamble/cJSON> |
| stb_image | MIT or public domain, Copyright (c) 2017 Sean Barrett | <https://github.com/nothings/stb> |

SDL2, SDL2_ttf, ALSA and GLES are the device's own system libraries and are not shipped.

## Ported source

- **Vibe** by Ponjen (GPL-3.0), the upstream of Sonata:
  <https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick>
- **Glow H2 1.3 DSP core** (tube coloration stage in Sonata), written by a friend of the maintainer,
  GPL-3.0. Details in [`apps/sonata/THIRD_PARTY_LICENSES.md`](apps/sonata/THIRD_PARTY_LICENSES.md).
- **libbs2b 3.1.0** crossfeed filter design (`libs/brick_audio/src/crossfeed.c`),
  Copyright (c) 2005 Boris Mikhaylov, MIT: <https://bs2b.sourceforge.net/>. License text below.
- **zfast_crt / zfast_lcd** shaders, Copyright (C) 2017 Greg Hogan (SoltanGris42), GPL-2.0-or-later,
  and other presets from [libretro/glsl-shaders](https://github.com/libretro/glsl-shaders). Details in
  [`apps/jellyfin/THIRD_PARTY_LICENSES.md`](apps/jellyfin/THIRD_PARTY_LICENSES.md).

## Fonts and data

| File | License |
| :--- | :--- |
| `font.otf`: Noto Sans CJK JP, (c) 2014-2021 Adobe | SIL Open Font License 1.1 (notice embedded in the font) |
| `fb_5_symbols2.ttf`, `fb_6_symbols.ttf`: Noto Sans Symbols, (c) 2022 The Noto Project Authors | SIL Open Font License 1.1 (notice embedded in the font) |
| `cacert.pem`: Mozilla CA bundle, as distributed by <https://curl.se/docs/caextract.html> | MPL-2.0 |

## BSD 3-Clause (Tailscale)

Copyright (c) 2020 Tailscale Inc & AUTHORS.

Redistribution and use in source and binary forms, with or without modification, are permitted provided
that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the
   following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and
   the following disclaimer in the documentation and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or
   promote products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

## MIT (BlueALSA)

Copyright (c) 2016-2026 Arkadiusz Bokowy

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the
following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial
portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO
EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR
THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## MIT (libbs2b)

Copyright (c) 2005 Boris Mikhaylov

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## FFTPACK license (PFFFT)

```text
Copyright (c) 2013  Julien Pommier ( pommier@modartt.com )

Based on original fortran 77 code from FFTPACKv4 from NETLIB
(http://www.netlib.org/fftpack), authored by Dr Paul Swarztrauber
of NCAR, in 1985.

As confirmed by the NCAR fftpack software curators, the following
FFTPACKv5 license applies to FFTPACKv4 sources. My changes are
released under the same terms.

FFTPACK license:

http://www.cisl.ucar.edu/css/software/fftpack5/ftpk.html

Copyright (c) 2004 the University Corporation for Atmospheric
Research ("UCAR"). All rights reserved. Developed by NCAR's
Computational and Information Systems Laboratory, UCAR,
www.cisl.ucar.edu.

Redistribution and use of the Software in source and binary forms,
with or without modification, is permitted provided that the
following conditions are met:

- Neither the names of NCAR's Computational and Information Systems
Laboratory, the University Corporation for Atmospheric Research,
nor the names of its sponsors or contributors may be used to
endorse or promote products derived from this Software without
specific prior written permission.

- Redistributions of source code must retain the above copyright
notices, this list of conditions, and the disclaimer below.

- Redistributions in binary form must reproduce the above copyright
notice, this list of conditions, and the disclaimer below in the
documentation and/or other materials provided with the
distribution.

THIS SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING, BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE CONTRIBUTORS OR COPYRIGHT
HOLDERS BE LIABLE FOR ANY CLAIM, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS WITH THE
SOFTWARE.
```
