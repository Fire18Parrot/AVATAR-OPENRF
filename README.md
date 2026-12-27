# AVATAR-OPENRF

**Website: [fire18parrot.github.io/AVATAR-OPENRF](https://fire18parrot.github.io/AVATAR-OPENRF/)**

Open radio software for Walksnail Avatar, using an RTL8812EU WiFi adapter. It works in both directions:
- **Receive:** watch your VTX on an Android phone or a Linux PC, with the goggles off.
- **Send (new, experimental, Linux):** show a picture, a video or your screen on your Avatar goggles, with the VTX off. See [Streaming to the goggles](#streaming-to-the-goggles).

Until 25 December 2026 this project was called AVATAR-OPENRX, because it could only receive. The receiver's programs keep the name `avatar-openrx`.

> [!WARNING]
> **This software transmits.** The VTX only sends video while it hears "goggles", so the adapter imitates them, from Start until Stop, around the chosen channel. It is experimental and comes without any warranty. Check that you may transmit on these frequencies where you are, use it only with your own VTX, and always run the VTX with its antenna and a fan. Do not rely on it for flying.

The receiver (Android app and Linux window) and the streamer are two programs with their own version numbers. Releases of the receiver are tagged `receiver-v…`, those of the streamer `streamer-v…`; before that, up to `v0.4.1` were the receiver and `v0.5.0` is the streamer.

## What works
| | |
|---|---|
| Second adapter (Linux) | an RTL8822CU (0bda:c82c) as an extra receiver, see below. RTL8812CU (0bda:c812) or a second RTL8812EU should work too, but are untested |
| Adapter | RTL8812EU (USB ID 0bda:a81a) for sending and receiving |
| RTL8812BU | experimental, Android only: TP-Link Archer T4U v3 (2357:0115) on USB 3, 5878 MHz, 720p. Contributed and tested by timaa66 with one adapter; in our app since receiver 0.6.0 (use 0.6.1 or later: 0.6.0 can lose the link), on a powered USB hub, not tested by us, see [docs/RTL8812BU.md](docs/RTL8812BU.md). For Windows there is their [browser viewer](https://github.com/Fire18Parrot/AVATAR-OPENRF/issues/2) |
| VTX tested | Avatar V2 1S, Avatar V2 HD kit (single antenna) |
| Phone tested | Poco F4 GT (arm64, Android 10 or later needed) |
| Video | 720p60, 720p100, 1080p60, 1080p100; about 1.3 Mbit/s; with "More video data" (experimental) 2-4 Mbit/s, or about 8 Mbit/s with two adapters on Linux |
| Recording | what you watch, without re-encoding: MP4 in the phone's gallery, MKV on the PC |
| VTX settings | picture size, VTX power, standby, scene, exposure, saturation, sharpness, white balance, rotation, shape, noise reduction, anti-flicker, the VTX's own recording (see below) |
| Channels | 5735, 5770, 5805, 5839 MHz; a few extra ones behind a switch, not tested |
| Desktop window (Linux) | picture, OSD with your own font, recording, binding, settings, receiver details over the picture |
| Other | binding, or using your own goggles' ID without binding, telemetry, flight controller OSD, adapter power |

**Known problem:** with "More video data" the VTX can freeze and drop out for about 8 seconds (once in a 4-minute test). In normal mode this did not happen in 4 minutes. The cause is not known.

**40 MHz channels** are not supported. The adapter can take a fixed number of samples in each capture and only so many captures a second over USB 2. At 40 MHz it would get no more video data than at 20 MHz, and the signal would need to be about 3 dB stronger. Flight range has not been measured.

### VTX settings
The VTX stores every setting, also with the power off. The app cannot read the present values, so its sliders start at the factory's values.
- **Picture size:** the picture stops for 5 to 15 seconds while the VTX changes. All sizes share the same data rate, so 1080p100 has the least data for each picture.
- **VTX power:** 25 to 700 mW; small VTXs limit it themselves. Without "Standby until armed" switched off, a disarmed VTX stays at low power whatever you set. In a test at close range, going from 25 to 200 mW made the signal about 11 dB stronger. More power means more heat, and it is on you to know what is allowed where you are.
- **Shutter and ISO:** the V2 1S stores them, but its picture did not change. The firmware uses them only with other cameras.
- **Left out on purpose:** formatting the VTX's memory and the factory reset.
- Tested on air: picture sizes, VTX power, standby, rotation, shape, sharpness, white balance, shutter, ISO. The others use the same message with the values of the goggles' menu, but have not been tried.

## Android app
1. Connect the adapter by USB OTG and allow access to it.
2. First time, with your own Avatar goggles: switch goggles and VTX on, wait for the picture and tap **Use my goggles' ID**. The app only listens and reads the IDs. Then switch the goggles off and tap Start. The VTX answers both, and nothing has to be bound again. The idea comes from [timaa66](https://github.com/Fire18Parrot/AVATAR-OPENRF/issues/2). Without goggles: put the VTX in bind mode with its button and tap **Bind new VTX**. A VTX remembers one pair of goggles, so afterwards your real goggles must be bound again before they can use it.
3. Tap **Start** and wait about 40 seconds. Tap the picture for the menu.

The app makes its own random goggles ID on its first start. Adapter power starts at the lowest level; raise it for range.

Build (JDK 17, Android SDK 35, NDK 28.2.13676358, CMake 3.31.6, Gradle 8.13):
```
git clone --recursive https://github.com/Fire18Parrot/AVATAR-OPENRF
cd AVATAR-OPENRF && ./build.sh          # ./build.sh x86_64 for the emulator
```

## Linux AppImage
Download `avatar-openrx-x86_64.AppImage` from the [releases](https://github.com/Fire18Parrot/AVATAR-OPENRF/releases), make it executable and double-click it: a window opens with the picture, start, record, binding and all settings. The first time, press "Allow use of the adapter", then plug the adapter in again, and press "Use my goggles' ID" or bind your VTX.
- **F11** or a double click: full screen. **Ctrl+R**: record. **F3**: receiver details over the picture (signal, losses, data rate, what each adapter does, what the VTX reports).
- **OSD font**: choose a picture (PNG or BMP) or a Betaflight `.mcm` file. Pictures: 16 characters a row, 256 or 512 in all, or 256 or 512 below each other; every character 2:3, transparent or grey 7f7f7f around it.
- **In a terminal** it starts the old menu instead; `avatar-openrx gui` opens the window from there. While watching in the terminal, type VTX settings, for example `res:1080:60`; `settings` lists them. Only this way needs `mpv` or `ffplay`.

Needs a processor from about 2013 or newer (AVX2), and Ubuntu 22.04 or anything newer. With your own goggles, press "Use my goggles' ID" (see the Android app above). Otherwise it keeps its own goggles ID, so bind the VTX to it, or enter the IDs that the Android app shows. Build it yourself with `appimage/build.sh`.

### Second adapter
"Use a second adapter too" (menu item 10, or `live -2`) uses another adapter as well. It only listens, and its blocks go into the same picture, so a block that one adapter loses can come from the other. Point their antennas differently for the best effect. In our test the picture stayed at 60 pictures a second while everything from the first adapter was thrown away. More range is likely, but not measured.
- **More data:** with "Ask for more video data" on, the two share the work: the VTX is called every second frame instead of every third, and each adapter catches different blocks. In our test over two minutes that gave 8 Mbit/s at mostly 50 to 60 pictures a second. The same request with one adapter gave 5 Mbit/s, about 36 pictures a second and two dropouts. The picture stops for about 5 seconds when sharing starts. While sharing, one adapter cannot replace the other; if one stops, the program goes back to the normal way by itself after some seconds.
- Choose "USB permission" in the menu again if you used an older version: the rule now covers the second adapter.
- Its WiFi is off while you watch. Don't use the adapter that gives you internet.
- If the first adapter fails to start, plug the two into ports that are not next to each other.
- Start-up time can depend on the USB port: ours took 48 seconds on one port and 1 to 4 on another of the same PC.

## Streaming to the goggles
`avatar-stream` puts a picture, a video or your screen on the goggles, live, at 720p and 30 pictures a second. One RTL8812EU takes the place of your VTX.

> [!WARNING]
> Use it only with your own VTX and goggles, on a desk, never while anyone is flying nearby: it sends continuously on 5839 MHz, with a WiFi packet 80 MHz wide (5775 to 5855 MHz). The picture is not encrypted, so anything on a shared screen can be received by others.

**What works:** tested with one pair of V1 goggles whose usual partner is a V2 1S. About 24 to 28 pictures a second arrive and the goggles report roughly 95 ms of delay.

**What does not work yet:**
- Binding has been tried once, with goggles that already knew the VTX ID. Bind mode answers only the goggles whose ID you entered.
- In a 50 s test on a desk, 2 of 5378 reports from the goggles showed lost video. After a loss the program sends a whole picture to repair the damage. Small text is hard to read at 1.4 Mbit/s.
- Only channel 5839 MHz, only 1280x720, no sound, no OSD.

Keep the real VTX switched off while you stream.

**Download:** `avatar-stream-…-x86_64.AppImage` from the [releases](https://github.com/Fire18Parrot/AVATAR-OPENRF/releases). Make it executable and double-click it. The first time, press Start and allow use of the adapter, then plug the adapter in again. Enter the IDs of your own VTX and goggles (see below). With arguments it works like `stream/avatar-stream` below. It needs a processor with AVX2 and Ubuntu 22.04 or anything newer.

**Or build it** (next section; also needs x265 and FFTW, `fftw3f`; tested with x265 4.4), then
```
stream/avatar-stream ids VTX_ID GOGGLES_ID     # once; 8 hex digits each, of your own pair
stream/avatar-stream                           # window: test card, picture, video, screen, binding
stream/avatar-stream video.mp4 -t 60           # or without the window: a file or the word screen
stream/avatar-stream video.mp4 -b              # bind first: start this, then press the bind button on the goggles
```
**Finding your IDs:** goggles announce their own ID and, while linked, that of their VTX. Link your goggles with your VTX on 5839 MHz, then listen for 10 seconds. With the made-up IDs below nothing is sent:
```
stream/avatar-stream ids 1900a1b2 1900c3d4
VERBOSE=1 stream/avatar-stream picture.png -t 10 | grep goggles     # "goggles GOGGLES_ID calls VTX_ID"
```
`calls ffffffff` means that the goggles are not linked. We checked this without a VTX, so only the goggles ID.

The program runs `ffmpeg` for files. The screen needs Python with PyGObject, dbus and GStreamer's PipeWire plugin; your desktop asks which screen to share. The window needs Qt 6. The radio takes about 40 seconds to start; after that you can change the picture without stopping it. Settings from the environment: `KBIT` (1450), `FPS` (30), `TEMP_C`, the VTX temperature the goggles display (69.42 by default; they show 300 and above as 50).

**How it works:** a WiFi adapter cannot send the VTX's signal directly. So the program computes, for every 7.163 ms frame, the data of one 64,980-byte WiFi packet whose waveform resembles the VTX's burst: 2048-carrier OFDM, BPSK, sent twice, LDPC coded. A program in the adapter's chip releases each packet at the right moment after the goggles' beacon. The video is H.265: a whole picture every second for the first 5 s, then one every 10 s and after each loss, and only the changes in between. It carries the VTX's own parameter sets, because the goggles refuse others, and a message that announces the picture format, without which their decoder never starts. After power-on the goggles listen only for the layout of a VTX with two antennas; the program answers in that layout until they switch to one antenna. `stream_test` runs the same path without sending. The tables come from `stream/tables`.

## Building for Linux
Needs a C++20 compiler, CMake, pkg-config and libusb-1.0; `mpv` or `ffplay` to watch in the terminal version. With Qt 6.2 or newer (Widgets, OpenGLWidgets) and libavcodec the window is built too: `build-pc/avatar-openrx-gui --assets app/src/main/assets`.
```
cmake -S pc -B build-pc && cmake --build build-pc -j
build-pc/live -L app/src/main/assets /dev/null                      # sends nothing: prints the IDs of your goggles and VTX while they are linked
build-pc/live -b app/src/main/assets out.hevc                       # bind, prints the VTX ID
build-pc/live -v VTX_ID app/src/main/assets - | mpv --profile=low-latency --demuxer=lavf --demuxer-lavf-format=hevc -
```
You need write access to the USB device. The other options are at the top of `native/tools/live.cpp`.

## How it works
- The VTX expects a beacon from the goggles every 7.163 ms. Each beacon is an ordinary 40 MHz WiFi packet whose data is calculated so that its waveform contains the beacon (`native/avatar/beacongen.cpp`).
- Between beacons the adapter captures raw samples in time with the VTX, using programs loaded into its chip (`native/fw`, sources in `third_party/wifi-sdr`).
- `native/avatar/decoder.h` turns the samples into data: OFDM with 2048 carriers, QPSK, 16QAM or 64QAM, rate 1/2 LDPC. `Reorder` and `Pictures` in `engine.cpp` make HEVC pictures from it.
- The beacon also asks for a modulation. Normal mode asks for QPSK. With noise added to recordings, it could still be read at a signal about 15 dB weaker than 64QAM needs. This is a calculation, not a flight test.

## Porting to another radio
Want to use an SDR or another WiFi adapter? [docs/PORTING.md](docs/PORTING.md) explains what the radio must do, the timing, the beacon, the video signal, which files to reuse, and a step-by-step order. Section 9 is about sending to the goggles, with ready I/Q samples for SDRs. For receiving, in short:
1. Decode a recording with `decode_file`, then a recording from your own radio while the real goggles run the link.
2. Send the beacon every 7.163 ms (every 21.5 ms once linked) at channel + 2.5 MHz: as I/Q samples (`beacon_iq`), or as WiFi packets if the radio can send nothing else.
3. Capture between the beacons, keep the capture window on the burst, and give the samples to `decoder.h`.

## Thanks
A big thank you to [MH1412](https://github.com/mh1412): the video decoder builds on their Artosyn reverse engineering, and they kindly agreed to it being published here.[^mh1412] Thanks also to the authors of [devourer](https://github.com/snokvist/devourer) and [wifi-sdr](https://github.com/snokvist/wifi-sdr), which make the adapter usable as a radio.

Thank you to [timaa66](https://github.com/timaa66) for the decoder that reads much weaker video ([#3](https://github.com/Fire18Parrot/AVATAR-OPENRF/pull/3)), the RTL8812BU receiver ([#4](https://github.com/Fire18Parrot/AVATAR-OPENRF/pull/4)) and the idea of using your own goggles' ID ([#2](https://github.com/Fire18Parrot/AVATAR-OPENRF/issues/2)).

## Licence
GPL-2.0-only, see [LICENSE](LICENSE). Exceptions and other people's parts: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Not connected with Caddx, Walksnail or Artosyn; the names are used only to say what this works with.

## Support
Like it? You can [chip in €1 on Ko-fi](https://ko-fi.com/cynyxaerospace). The goal is €35 for an Ascent Lite Plus VTX. The software stays free either way.

[^mh1412]: Uses material from [Artosyn-Reverse-Engineering](https://github.com/mh1412/Artosyn-Reverse-Engineering) by MH1412, with permission: pilots, carrier scrambling, bit order and data scrambler. Details in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
