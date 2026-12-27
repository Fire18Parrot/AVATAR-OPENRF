# RTL8812BU: what works and what we learned

Tested up to 27 December 2026 by timaa66 with one TP-Link Archer T4U v3 (`2357:0115`, RTL8812BU, the 8822B chip), a Galaxy S25 Ultra (Android 17), Avatar Goggles X and an Avatar VTX on 5878 MHz, 720p100. Software and text were made with the help of Claude (AI). One adapter, one phone, one place: please try it on yours and say what differs.

**Experimental. For tests on the ground with the props off, not for flying.** It transmits near 5870 MHz, 40 MHz wide. Check that you may, use only your own VTX, with its antenna and a fan.

## State

| | |
|---|---|
| Works | live video, your own goggles' ID without binding, telemetry, OSD, adapter power, automatic data rate |
| Does not work yet, or was not tried | binding, VTX commands, other channels than 5878 MHz, 1080p, a second adapter |
| Radio to picture | 10 to 12 ms near the VTX, 15 to 47 ms on average with a weak signal, plus about 5 ms to the screen |
| Camera to screen | 53 and 54 ms, measured in the app (an earlier build) |
| Long run | 20 minutes on a desk: no loss of link, no frozen picture, 100 pictures a second, 0.3 % of the blocks lost (an earlier build) |
| Range | about the same as the Goggles X, at the same VTX output level (its low-power standby) and under the same conditions. It depended much on how the antennas were held |
| Power | use a powered USB 3 hub. Plugged straight into a Galaxy S25 Ultra, the adapter kept dropping off USB within seconds, in fpvDROID too. On the powered hub it was stable |

It receives with both antennas and always sends from the first. Receiver 0.6.0 also changed the sending antenna, which broke the link: see the open questions.

## How it differs from the RTL8812EU way

- The adapter captures **without gaps** at 20 MS/s over USB 3, from both antennas, 12 bits each. So every block can be read, not a part of each burst. It needs a USB 3 port.
- The radio is tuned to 5870 MHz, 40 MHz wide. The video lies at +8 MHz of that and the beacon is made for that offset.
- A small program runs inside the adapter's own firmware (in its RAM only): it ships the samples and opens the send queue once every 7.163 ms.
- The library is separate (`libt4u.so`, plain C, `t4u.h`), because it needs its own changed wifi-sdr and devourer. The RTL8812EU path is not touched.

## What we learned

1. **Weak video failed in the decoder, not on the air.** In the two-antenna layout each symbol uses one of two pilot combs, and which one was decided symbol by symbol. That fails below about 8 dB whatever the modulation, so asking for QPSK gave no more range than 16QAM. Deciding it once for the whole block reads QPSK down to 1 dB and 16QAM to 6 dB. The RTL8812EU's decoder has the same code; see the separate pull request for `native/avatar/decoder.h`, with a check that needs no radio.
2. **Choose the antenna for each block.** One of the two antennas can fade by more than 20 dB while the other is fine. A decoder that stays with one of them reports a weak signal that is not there.
3. **Registers must not be read or written freely while the capture runs.** The chip then executes most writes with the data of the last *read* (this was known in wifi-sdr). A status read ten times a second ended the runs within a minute. Every change goes through a read of the wanted value, the write, and a check (`stream88xx.cpp`, `live_gain`).
4. **Much receiver gain stops the sending.** With the gain index (IGI) at 29 to 41 the send queue filled up within 0.2 s; it was never seen above that. Turning off carrier sense (`0x520` bits 14 and 15, `0x524` bit 11) made no difference. Keeping IGI at 48 or more avoids it and costs no reception, as the noise is still far above the converter's steps. **We do not know the cause.**
5. **Old calls are worse than none.** When the queue is full, what leaves is up to 0.15 s late. When the VTX repeats its last blocks (it did not hear a call), we now send nothing for 24 periods so that the queue empties.
6. **After a dropout, look for the VTX's answer all the time.** Once it has let go, it sends its BPSK answer again and again. We missed it for 6 seconds with a good signal because the video decoder kept every thread busy.
7. **Silence before calling again:** `PORTING.md` advises 2.4 s. With this adapter it was better to go on calling through a fade, and to be silent only when that has failed twice. This comes from few dropouts, so take it with care.
8. **Changing the data rate works here:** QPSK below about -13.5 dB of error, 16QAM again after a while above -18 dB. The decoder must recognise the modulation from the signal's shape, or it loses blocks at each change.

## Open questions, good places to start

- Why does much gain block the sending (4)?
- Why does sending from the second antenna not work? Receiver 0.6.0 did so when that one received 3 dB better (`0x93c[31:20]` from 1 to 2, written during the capture, as rtw88 does for path B). In all three tries on a desk the VTX had answered, and stopped hearing us within two seconds of the change; it did not come back until a restart. A fourth try, in which the antenna was not changed, linked and stayed. The other settings for path B (`0x80c`, `0x940`) looked right. It is off since receiver 0.6.1 (`tx_antenna` in `t4u.cpp`): 2 minutes on the desk without a loss of link or a frozen picture.
- With the VTX in standby, the signal at the edge of range was weaker than free space would give. The goggles had the same range there, so the cause is probably not in the adapter. With more VTX output nothing was measured yet.
- The uplink is probably the next limit when the VTX leaves standby: it sends more, but hears no better.
- Two blocks of samples (0.4 ms each) are missing every 102 ms, which costs about 0.3 % of the video. Clearing bit 3 and setting bit 4 of `0x550` did not change that.
- Other channels: the adapter is tuned 8 MHz below the video. Other centres should work, none was tried.

## Build

Linux, with the Android SDK (NDK 28.2.13676358, CMake 3.31.6), `binutils-mipsel-linux-gnu`, `python3` and `xxd`:

```
bash native/t4u/get_radio.sh      # fetches wifi-sdr and devourer, applies native/t4u/radio/changes.patch, assembles the chip's program
ANDROID_HOME=... bash native/t4u/build.sh
```

Then build the app as usual. Without these steps it builds too, but says that it has no support for this adapter. The app in our releases includes it since receiver 0.6.0.

## Use

First allow **Extra channels** and choose 5878 MHz, on the VTX and goggles too. With the goggles and the VTX linked, tap **Use my goggles' ID**. Turn the goggles off, tap **Start**. If the adapter is on USB 2, the app switches it; start again after three seconds.

- **More video data** is automatic with this adapter. Off means always QPSK.
- **Volume down** marks a place in the log while you walk. **Copy log** leaves the IDs out.
- **Save weak signal sample** writes a few captured blocks to Download. They are raw radio with your IDs in them: do not publish the file.
