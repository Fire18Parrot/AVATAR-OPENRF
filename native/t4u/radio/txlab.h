// SPDX-License-Identifier: GPL-2.0-only
// An experiment: can an RTL8812BU send the goggles' beacons of a Walksnail Avatar link while it captures? After
// AVATAR-OPENRF's engine.cpp and framelock_tx.h (GPL-2.0-only). It transmits.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
struct TxLabOpts {
  uint32_t goggles = 0, vtx = 0;
  int channel_mhz = 5878, centre_mhz = 5870; // the video's centre, the radio's (HT40)
  double fine_hz = 66654;                    // the goggles' carrier against this adapter's, less beacongen's own 1046 Hz
  int power = 0;                             // flat TX power index, 0..63 (half dB steps)
  bool tx_antenna = false;                   // live: send from the antenna that receives better (otherwise always the first)
  bool autorate = false;                     // live: ask(3) means 16QAM while the signal is strong enough, QPSK otherwise
  bool keep_weak = false;                    // live: keep a few captured blocks of weak signal, see TxLab::weak()
  bool capped = false;                       // power: no more than the adapter's own calibrated level
  double gain_db = 17;
  int way = -1;                              // how the chip is taken over (txlab.cpp, ways); -1: only find out which one lets it send
  bool live = false;                         // keep the link up and hand out the pictures
  int pace = 0;                              // live: call in every third slot (0), every second (1), every one as the goggles do (2), but for the slots where the capture is due to have a gap; really every one (3)
  int fd = -1;                               // Android: the adapter, already opened by the app
  bool send = true;                          // false: a dry run, everything but the packets
};
class TxLab {
public:
  // on_json: one JSON object a call; on_file: a finished recording (6 bytes a sample) and its header; send: a USB block to the
  // bulk-OUT endpoint, copied before it returns. All from the lab's threads.
  struct Out { std::function<void(const std::string &)> json; std::function<void(const std::string &, const uint8_t *, size_t)> file; std::function<void(int, const uint8_t *, size_t)> send; std::function<void(const uint8_t *, size_t)> video; std::function<void(const std::vector<uint8_t> &)> message; }; // video: one HEVC picture (Annex B); message: what the VTX says beside the video; send may be left out where libusb works by itself (not in a browser)
  TxLab(const TxLabOpts &, Out);
  ~TxLab(); // stops, and leaves the send queue closed
  bool running() const;
  std::vector<uint8_t> weak();  // live: those blocks, empty when there are none
  void ask(int step);  // live: the rate step asked from the VTX (2: QPSK ... 5)
private:
  struct Impl;
  std::unique_ptr<Impl> p;
};
