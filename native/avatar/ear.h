// SPDX-License-Identifier: GPL-2.0-only
// Labels: [M] measured, [C] read from firmware code, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX).
// Listens for goggles on the channel and reads their beacon: their own ID and the VTX they call. Nothing is ever sent from here.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "bdec.h"
namespace avrx {
struct Heard { uint32_t goggles = 0, vtx = 0xffffffffu; bool linked = false; };   // vtx: ffffffff while they search for any
// The IDs in a beacon's 36 bytes; false: damaged, or none of the kinds we know.
// [C, M] byte 2 = length of the message, top bits of byte 3 = link state (3: linked), 17-20 = goggles, 21-24 = VTX. 22 .. 33: with less there is no VTX
// ID in
// it, more does not fit before the check bytes.
inline bool beacon_ids(const uint8_t *m, Heard &h) {
  auto id = [&](int k) { return uint32_t(m[k]) << 24 | uint32_t(m[k + 1]) << 16 | uint32_t(m[k + 2]) << 8 | m[k + 3]; };
  if (m[2] < 22 || m[2] > 33) return false; h.goggles = id(17); h.vtx = id(21); h.linked = (m[3] >> 6) == 3; return h.goggles != 0 && h.goggles != 0xffffffffu;
}
// All computed, for a beacon of 937 us and a capture of 816 us that needs the known symbol 2 and the last data symbol: the capture may begin 118 to 224
// us
// after the beacon does. -165 is near the middle. 430 us a step: less than the 610 us in which a capture sees both known symbols; 17 steps are a whole
// frame. The gains, 60 and 5 us, and the counts below are [G].
// Gains: middle, less sensitive, more sensitive. The channel may hold anything from goggles beside us to some far away.
// Where to look next. Captures come once per frame, a little shorter than a beacon, so they are moved until one lies on it.
struct EarAim {
  static constexpr double kAim = -165, kStep = 430; static constexpr int kGains[3] = {0x40, 0x4c, 0x38};   // us
  int hold = 0, miss = 0, steps = 0, turn = 0; bool lock = false;
  // found, at (us): what the capture showed. Returns how far to move the captures, 0 = stay. gain: set when a whole frame was searched in vain
  double next(bool found, double at, int &gain) {
    if (hold > 0) { hold--; return 0; }                                        // the last move is not in force yet
    if (found) { miss = steps = 0; const double d = at - kAim; lock = std::abs(d) < 60; if (std::abs(d) < 5) return 0; hold = 4; return d; }
    // 40 misses (.3 s) before the place is given up: a damaged beacon is normal, a new place takes long to find.
    if (lock && ++miss < 40) return 0; lock = false; miss = 0; hold = 3; if (++steps >= 17) { steps = 0; gain = kGains[++turn % 3]; } return kStep;
  }
};
#ifdef AV_RADIO
// Until on_beacon returns false, or keep does. Returns a radio fault, or nothing.
inline std::string listen(wsdr::Session &s, double beacon_off_hz, const std::function<bool(const Heard &)> &on_beacon, const std::function<bool()> &keep) {
  // The beacon may lie outside the 20 MHz we record; it then shows up folded to the other side, at this frequency.
  const double centre = std::remainder(beacon_off_hz, 20e6); std::mutex m; std::condition_variable cv; std::deque<Shot> q; bool end = false; std::atomic<bool> enough{false}; std::atomic<uint32_t> corr{0}; std::atomic<int> gain{0};
  std::thread dec([&] {
    // The capture unit gives 12 bits, two's complement: antenna A in bits 0-23 (Q above I), antenna B in 32-55 (I above Q) [M]. Same as samples() in
      // engine.cpp.
    BeaconDec d; EarAim aim; uint32_t tag = 1; std::vector<std::complex<float>> a(16320), b(16320); auto s12 = [](uint64_t u) { const int k = int(u & 0xfff); return float(k > 2047 ? k - 4096 : k); };
    for (;;) {
      Shot x; { std::unique_lock l(m); cv.wait(l, [&] { return end || !q.empty(); }); if (end) return; x = std::move(q.front()); q.pop_front(); }
      // + 1: skips the first word [G].
      for (int i = 0; i < 16320; i++) { const uint64_t w = x.w[size_t(i) + 1]; a[size_t(i)] = {s12(w), s12(w >> 12)}; b[size_t(i)] = {s12(w >> 44), s12(w >> 32)}; }
      const auto g = d.read(a, centre, &b); Heard h; if (g.ok && beacon_ids(g.m, h) && !on_beacon(h)) enough = true;
      // Tag 0 is "no correction", so it is skipped.
      int gn = 0; const double mv = aim.next(g.found, g.at / 20, gn); if (gn) gain = gn; if (mv != 0) { if (!(++tag & 255)) ++tag; corr = (tag & 255) << 24 | (uint32_t(int32_t(std::lround(mv * 5))) & 0xffffff); }
    }
  });
  // 35815 = one frame (7163.0 us). At most 4 waiting: older ones would only make the aim lag behind.
  std::string err; { FrameLock fl(s, EarAim::kGains[0], {35815}); err = fl.run([&](Shot &&x) { { std::lock_guard l(m); if (q.size() < 4) q.push_back(std::move(x)); } cv.notify_one(); return !enough && keep(); }, [&] { return corr.exchange(0); }, [&] { return gain.exchange(0); }); }   // no tx_period5: the send queue stays closed
  { std::lock_guard l(m); end = true; } cv.notify_all(); dec.join(); return err;
}
#endif
} // namespace avrx
