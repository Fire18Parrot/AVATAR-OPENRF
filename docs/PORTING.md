# Porting the video link to another radio

What a radio must do to replace the goggles, and which files to reuse. Everything here was measured on, or read from, an Avatar V2 1S and its goggles on 20 MHz channels, unless marked otherwise. Only use it with your own VTX, and check your local rules: a port transmits.

## 1. What the radio needs

| | Minimum | Better |
|---|---|---|
| Receive | 20 MS/s complex, about 19 MHz wide, 5.65-5.9 GHz | 22.4 MS/s or more, two antennas |
| Capture | 0.8 ms at a known time, about 180 times a second | without gaps |
| Transmit | the beacon of section 3 once in about 21.5 ms, within a few 10 us | every 7.163 ms |
| Duplex | switch from sending to receiving in about 0.5 ms | |
| Clock | receive and send times on one clock | |

Two ways to send the beacon:
- **The radio can send I/Q samples** (most SDRs): use `beacon_wave()`. Easiest.
- **The radio can only send WiFi packets**: use `BeaconMaker`. It finds the payload of a 40 MHz, MCS7, short-guard packet (BCC, scrambler seed 71) whose waveform contains the beacon. The chip must use exactly that seed and send the payload unchanged. The packet is a compromise: every beacon carries distortion.

Receive-only does not work: the VTX stops its video 2 to 3 seconds after the last beacon.

## 2. Timing

- One period is **7163.055 us**. The goggles are the master; the VTX follows the beacons. Correct your receive window slowly from the measured burst start, as `Tracker` in `engine.cpp` does.
- In each period the VTX sends one burst of 50 symbols (5.14 ms). The goggles' beacon was seen between two bursts, about 5.65 ms after the burst starts.
- The beacon's centre is **channel + 2.5 MHz**, the video's centre is the channel itself (5839 MHz: beacon at 5841.5).
- Starting a link: 150 searching beacons, then connected ones. Up to number 220 one goes out in every period, after that this project sends every third. Video starts 1.2 to 1.6 s after the first beacon.
- After a lost link, stay silent for 2.4 s before calling again. Calling earlier often made things worse.

## 3. The beacon

9 symbols at 5.6 MS/s: FFT 512, prefix 64, carriers -216 to 216 without 0. That is 4.7 MHz wide and 0.94 ms long. Symbols 0-2 are fixed, 3-8 carry a 36-byte message with a rate 1/2 LDPC code (576 bits).

| Byte | Meaning |
|---|---|
| 2 | length: 22 + bytes from 25 on |
| 3 | 08 + state in bits 6-7: 1 searching, 3 connected |
| 4 | frame counter 0-31 in bits 3-7; bit 0: pairing |
| 5 | bits 4-7: countdown of a handover |
| 6 | 2 normal, 1 during a handover |
| 7 | bits 0-2: modulation asked for (see below); bits 3-7: countdown of a channel change |
| 8, 9 (bits 0-1) | channel in MHz - 4900 |
| 9 (bits 4-7), 10 (bits 0-3) | second channel, ff = none |
| 10 (bits 4-6) | 4 = 20 MHz |
| 11-12 | measured level << 2 |
| 13-16 | `00 c0 06 00` searching, `00 c0 03 00` otherwise |
| 17-20 | goggles ID |
| 21-24 | VTX ID, ffffffff if not known |
| 25... | elements: `23` + 8-byte clock in us while searching; `04 00` in a handover; commands |

`beacon_message()` fills it in. To get samples: `beacon_iq -g GOGGLES -v VTX connected 300 out.cf32`. The files hold 5247 samples (32-bit float I/Q). The I/Q output was checked by calculation only; on air, only the WiFi packet way has been tested.

**Modulation (byte 7)**, all with the rate 1/2 code except 5:

| Value | Modulation | Noise test: readable from |
|---|---|---|
| 1 | BPSK | not tested |
| 2 | QPSK | about 8 dB |
| 3 | 16QAM | 12-14 dB |
| 4 | 64QAM | 22-24 dB |
| 5 | 64QAM, rate 2/3 | the decoder cannot read it |

The dB values come from noise added to recordings with 8 of 12 symbols per block. Complete blocks should do better. Do not switch often between values: the VTX changes its video rate each time, and patterns that did so made it drop out. A steady 2 is the safe start.

## 4. The video signal

| | |
|---|---|
| Symbols | 22.4 MS/s, FFT 2048, prefix 256, 1728 carriers (-864 to 864 without 0) |
| Pilots | every 9th carrier, moving from symbol to symbol; the VTX uses the two-antenna layout with one antenna silent |
| Burst | symbols 0-1 header (not needed), then 4 blocks of 12 symbols |
| Code | WiMAX LDPC, 2304 bits, rate 1/2, the checks of block row 5 inverted; 8 codewords per bit per carrier in each block |
| Bit order | codeword bit group s sits at 5185 s mod 18432, plus one 768-entry order inside each codeword |

All of it is in `decoder.h`, which has no radio in it:
```cpp
avrx::Tables tables("app/src/main/assets/tables.bin");
avrx::Decoder d(tables);
d.mix20 = 0;                       // video centre minus tuning, whole MHz
d.need = 8;                        // symbols of 12 needed to try a block
auto r = d.shot(words, count);     // one capture, at most one burst
for (auto &b : r.blocks) if (b.ok) use(b.rec.seq, b.rec.data, b.rec.user);
```
Input is 20 MS/s, one 64-bit word per sample, each value 12 bits signed: antenna A I in bits 0-11, Q in 12-23; antenna B I in 44-55, Q in 32-43. With one antenna, put the same samples in both. The easiest port converts to this format; a better one feeds 22.4 MS/s directly in place of `resample()`.

`r.sym0` is where the burst starts, in samples, for the timing loop. Keep one `Decoder` per thread. A PC core decodes roughly 15 to 60 blocks a second, depending on the machine; normal video needs all blocks you can catch, about 190 a second here.

## 5. From blocks to a picture

1. Each block has a sequence number (`seq`, 8 bits). The VTX repeats blocks in another order: sort them and drop doubles (`Reorder` in `engine.cpp`).
2. The data is an HEVC stream, Annex B, cut anywhere. `Pictures` collects whole pictures, `hevc_fill.h` fills lost parts so that decoders do not stop.
3. `rec.user` holds messages in front of the video: telemetry (`telemetry.h`) and the flight controller's OSD (`osd.h`).

## 6. Settings of the VTX

A command is split into pieces of up to 10 bytes. Each piece is an element of the beacon (byte 25 on; first byte = length << 2), sent in every third slot of the 32-slot loop. The VTX puts them together again.

```
FF 5A 0F  length(2)  sum of these 5 bytes  | payload |  sum of the payload(2)          all little-endian
payload = 20, message, FF 5A 00, command, sequence(2), length(4), sum of these 10 bytes, sum of the data(2), data
```

| Message | Command | Data | Answer (message in `rec.user`) |
|---|---|---|---|
| 1C camera | 1-31, see `request()` in `engine.cpp` | value, 4 bytes | exact copy |
| 1C camera | 08 picture size | 0, width(2), height(2), frames a second | exact copy, then the size message below |
| 0D system | 04, data starts with 35 | power (value + 4 = dBm), 0 = not automatic | same header, data `35 00` |
| 0D system | 04, data starts with 61 | 0 = standby until armed, 1 = full power at once | same header, data `61 00` |

Send a command until its answer comes, usually 1 to 7 times.

**After a change of size** the VTX sends a message that starts with `04`: width at byte 9, height at 13, frames a second at 17 (4 bytes each) and a number in the last 4 bytes. It sends no video until it gets the payload `08` + that number back, in the outer frame only. `new_size()` in `engine.cpp` does this.

The VTX does not check values and stores them for good. Keep to the list in `request()`.

## 7. Suggested order

1. **Decode a recording.** `decode_file` (`native/tools`) reads a file in the format above, `replay` makes video from it.
2. **Receive only.** Let the real goggles run the link, record a second of your channel, and decode it. Now tuning, level and sample format are right.
3. **Bind.** The VTX answers only the goggles ID it was bound with. Bind with this app or `live -b`, and write down both IDs. The answers are BPSK; `reply.h` reads them and `bindflow.h` has the five steps.
4. **Send.** First into a dummy load, and check with a second receiver: centre, time between beacons, length. Then with the VTX, lowest power, antenna and fan on.
5. **Close the timing loop,** then add the picture part.

If it does not work:

| You see | Likely reason |
|---|---|
| No answer at all | wrong centre (+2.5 MHz?), wrong goggles ID, spectrum mirrored (I and Q swapped) |
| BPSK, but never video | connected beacons missing, late, or with the wrong VTX ID |
| A bare carrier | the link was disturbed: be silent for 2.4 s |
| On the air, nothing decodes, also with this project's own program | the VTX is stuck: power it off and on |

## 8. RTL8812BU

A likely next adapter. [wifi-sdr](https://github.com/snokvist/wifi-sdr) measured 40 MS/s from both antennas without gaps on USB 3, enough for complete blocks. What is missing:
- sending in step with receiving: `framelocktx8822c.S` does this on the RTL8812EU and has no version for the BU's 8822B chip
- proof that the BU can send while it captures; nobody has tested this here
- a host class in place of `FrameLock` in `framelock_tx.h`
- the capture format differs: antenna B is in other bits (I 24-35, Q 36-47)
