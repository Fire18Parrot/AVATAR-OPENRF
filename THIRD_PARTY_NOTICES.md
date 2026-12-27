# Third-party parts

## OSD font

`app/src/main/assets/osd/BTFL_000.bmp`, the Betaflight OSD font of the HDZero goggles, from
[hdzero-goggle](https://github.com/hd-zero/hdzero-goggle) (`mkapp/app/resource/OSD/FC/BTFL_000.bmp`), unmodified, by
way of [kepyur](https://github.com/gilankpam/kepyur).

```
MIT License

Copyright (c) 2022 The HDZero Goggle Project

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Artosyn-Reverse-Engineering (MH1412)

`app/src/main/assets/tables.bin`, and the pilot, scrambler and bit-order constants in `native/avatar/decoder.h` and
`native/avatar/reply.h`, come from or build on
[Artosyn-Reverse-Engineering](https://github.com/mh1412/Artosyn-Reverse-Engineering) by MH1412 (revision fdc98c3),
used with the author's permission. That repository has no general licence, and its own notice says that the AR8030 tables
were supplied by independent research without a separate redistribution licence.

## LDPC graph

The rate-1/2 WiMAX parity graph (in `tables.bin` and `reply.h`) is from `wimax_ldpc_lib` by William Myers, copyright 2018,
MIT License, by way of the repository above.

## devourer, wifi-sdr, libusb

- [devourer](https://github.com/snokvist/devourer) (submodule, unmodified): GPL-2.0.
- [wifi-sdr](https://github.com/snokvist/wifi-sdr), revision 4b9149f: `third_party/wifi-sdr/src`, GPL-2.0-only by the headers of its files
  (`mt7921_sdr_ioctl.h`: BSD-3-Clause-Clear). Changed in December 2026: `fw/stream8822c.S`, `la88xx.*`, `stream88xx.h`, `stream_cu.cpp`
  (sending in step with the captures). `native/fw` holds its assembled on-chip programs.
- [libusb](https://github.com/libusb/libusb) (submodule, unmodified): LGPL-2.1-or-later.

## Only in the Android app: RTL8812BU (`libt4u.so`)

Built from `native/t4u` by timaa66 with [wifi-sdr](https://github.com/gilankpam/wifi-sdr), revision 3cb238e, and its devourer submodule, both GPL-2.0 and
changed by `native/t4u/radio/changes.patch`. `native/t4u/get_radio.sh` fetches exactly this source, `native/t4u/build.sh` builds the library.

## Only in the Linux AppImage

- [Qt 6](https://www.qt.io) (Ubuntu 22.04's packages, unmodified), used under GPL-2.0. Source: `apt source qt6-base qt6-wayland` on Ubuntu 22.04.
- [FFmpeg 7.1.1](https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz), only its HEVC decoder, built by `appimage/build.sh`: LGPL-2.1-or-later.
- Libraries that these need, from Ubuntu 22.04; their copyright files are in `usr/share/doc/avatar-openrx` inside the AppImage.

## Streaming to the goggles (`stream/`)
- `stream/tables/reply.py` and the tables made with it use the same material by MH1412 as the receiver (pilots, carrier scrambling, bit order, data scrambler), with permission.
- `parameter_sets.hevc` (the 88 bytes of video parameter sets), `headers.npz` and `answer_headers.npz` (header bits of bursts) and `status.bin` (one telemetry message) were recorded from our own VTX, because the goggles accept nothing else. They hold no picture.
- `framelock_slot.h`, `slottx.S` and `slottx.h` are based on wifi-sdr, GPL-2.0-only.
- [x265](https://github.com/Multicorewareinc/x265/tree/4.4) and [FFTW](https://www.fftw.org/), both GPL-2.0-or-later: linked, and included only in the AppImage of `avatar-stream` (x265 4.4 unmodified, built by `appimage/build-stream.sh`; FFTW from Ubuntu 22.04, source: `apt source fftw3`). That AppImage also holds Qt 6 as described above, but no FFmpeg. Started as separate programs: FFmpeg, GStreamer.
