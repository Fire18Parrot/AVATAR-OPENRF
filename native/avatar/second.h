// SPDX-License-Identifier: GPL-2.0-only
// A second adapter that only listens (it never sends). It is opened once the first one runs, follows the VTX with its own clock and gain, and hands over the blocks it decodes.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "decoder.h"
#if defined(AV_RADIO) && !defined(AVRX_ONE)   // AVRX_ONE: tests with an imitated radio
#define AVRX_TWO
#include "jaguar3/RtlJaguar3Device.h"
#include "framelock_tx.h"
#include "logger.h"
#endif
namespace avrx {
// What each adapter had of every block number, settled 64 blocks later.
struct Shares {
  std::array<uint8_t, 256> had{}; int64_t top = -1; uint64_t one = 0, two = 0, both = 0, none = 0;
  bool known(int seq) const { return top >= 0 && int8_t(uint8_t(seq - int(top & 255))) <= 0 && int8_t(uint8_t(seq - int(top & 255))) > -64 && had[seq & 255]; }
  void add(int seq, int who) {
    if (top < 0) { top = seq; had.fill(0); } const int d = int8_t(uint8_t(seq - int(top & 255))); if (d <= -64) return;
    for (int i = 0; i < d; i++) { top++; if (top >= 64) { uint8_t &h = had[size_t(top - 64) & 255]; (h == 3 ? both : h == 2 ? two : h == 1 ? one : none)++; h = 0; } } had[seq & 255] |= uint8_t(who);
  }
};
#ifdef AVRX_TWO
template <class Track, class Slots> class SecondRx {
  using clk = std::chrono::steady_clock; struct Item { uint32_t n; std::shared_ptr<Shot> s; ShotResult r; };
  const Tables &T; Slots sched; std::atomic<bool> redo{false}; std::function<void(const std::string &)> log; std::function<void(const ShotResult &)> out; std::function<bool()> video; std::function<bool(int)> useful; std::vector<uint32_t> iv;
  std::thread main; std::vector<std::thread> work; std::atomic<bool> halt{false}; std::mutex m; std::condition_variable cv; std::deque<Item> q; std::map<uint32_t, Item> done; uint32_t bn = 0, next = 0; bool end = false;
  std::atomic<int64_t> off{-1}; Track tr; std::atomic<int> newgain{0}, shift{999}; int wait = 0, seen = 0, had = 0, best = -1, bestk = 0, hunt = 0, misses = 0, calm = 0; bool eu = false; std::map<int, int> votes; std::array<int64_t, 256> last{}; int64_t nb = 1000;
  void decoder(int mix) {
    Decoder d(T); d.mix20 = mix; std::unique_lock l(m);
    for (;;) { cv.wait(l, [&] { return end || !q.empty(); }); if (end) return; Item x = std::move(q.front()); q.pop_front(); l.unlock(); d.lock_shift = shift; x.r = d.shot(x.s->w.data(), 16320); l.lock(); const uint32_t n = x.n; done.emplace(n, std::move(x)); for (auto it = done.begin(); it != done.end() && it->first == next; it = done.erase(it), next++) follow(it->second); }
  }
  // In order, under m. The four captures of the schedule must fall on the right one of three frames; the first adapter knows it from its own beacons, this one tries all three and stays where most blocks are.
  void follow(const Item &x) {
    const ShotResult &r = x.r; if (!x.s) return;
    // The carrier shift first: a single capture can be six steps off, and then its timing is wrong, too. So by vote, before the timing is touched.
    if (shift == 999) { if (!video()) votes.clear(); else if (r.sync) { votes[r.shift]++; bool sure = false; for (auto &z : r.blocks) sure |= z.ok; if (sure) { votes.clear(); votes[r.shift] = 8; }   /* a whole block cannot come from a wrong shift */ int a = 0, b = 0, k = 0; for (auto &v : votes) if (v.second > a) { b = a; a = v.second; k = v.first; } else b = std::max(b, v.second); if (a >= 8 && a > 2 * b) { shift = k; votes.clear(); misses = 0; tr.have = false; tr.locked = 0; /* no restart(): the chip keeps the last correction, and the tracker must know it */ tr.pick = 0; hunt = seen = had = 0; best = -1; log("second adapter: carrier shift " + std::to_string(k)); } } level_gain(r); return; }
    tr.add(*x.s, r); bool ok = false; for (auto &b : r.blocks) if (b.ok) { ok = true; evm = b.evm; } blocks += ok;
    if (r.sync) { if (ok && r.shift != shift) shift = r.shift; } if (calm > 0) calm--; const bool judge = calm <= 0 || video();   /* after a new schedule the VTX is called again: up to 6 s without video say nothing */ if (ok || !judge) misses = 0; else if (++misses > 500) { misses = 0; shift = 999; votes.clear(); return; }   // about 3 s without a block: wrong shift, or the VTX is gone
    // Counted are different blocks: on a wrong frame the VTX mostly repeats what it has just sent.
    int fresh = 0; for (auto &b : r.blocks) if (b.ok) { nb++; int64_t &l = last[b.rec.seq & 255]; fresh += nb - l > 100 && useful(b.rec.seq); l = nb; }
    if (tr.locked > 3 && judge) { seen++; had += fresh; if (seen >= 200) { const int y = had * 100 / seen; seen = had = 0;
      if (hunt < sched.div) { if (y > best) { best = y; bestk = tr.pick; } tr.pick = ++hunt < sched.div ? (tr.pick + 1) % sched.div : bestk; tr.locked = 0; if (hunt == sched.div && best < 25) { hunt = 0; best = -1; }   /* no video yet: a right frame gives 55 or more */ else if (hunt == sched.div) log("second adapter: frame " + std::to_string(bestk) + ", " + std::to_string(best) + " new blocks in 100 captures"); }
      else if (y < best * 7 / 10) { hunt = 0; best = -1; } } }
    level_gain(r); if (ok) out(r);
  }
  void level_gain(const ShotResult &r) {
    const float lv = std::max(r.rms[0], r.rms[1]); if (wait > 0) wait--; else if (r.sync && lv > 0) { level = lv; const float db = 20 * std::log10(lv / 200); const int g = std::clamp(gain + int(std::lround(db * (eu ? .7f : 1.f))), eu ? 0x38 : 0x20, eu ? 0x54 : 0x7f); if (std::abs(db) > 2.5f && g != gain) { gain = g; newgain = g; wait = 24; } }
  }
  void run(int primary, int centre, int bus, std::string port) {
    std::string err; for (int turn = 0; turn < 4 && !halt; turn++) { if (turn) for (int i = 0; i < 30 && !halt; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100)); if (halt) break;
      try {
        wsdr::OpenOpts o; if (!find(o, bus, port)) { if (!turn) log("second adapter: none found"); state = 3; return; }
        state = 1; auto lg = std::make_shared<Logger>(); lg->set_level(Logger::Level::Warn); o.channel = primary; o.bw = 40; o.offset = 1; o.thermal_track = false; wsdr::Session s(lg); s.open(o); s.reg().set_cap(4); { std::lock_guard l(m); chip = s.chip(); eu = chip == "RTL8822E"; }
        if (auto *dev = dynamic_cast<RtlJaguar3Device *>(s.radio()); dev && eu) if (const uint8_t cc = uint8_t(primary + 2); jaguar3::RadioManagementJaguar3::is_spur_combo_8822e(cc, CHANNEL_WIDTH_40)) dev->_radioManagement.spur_eliminate_8822e(0, CHANNEL_WIDTH_40);
        log("second adapter listens: " + chip); state = 2;
        do { std::vector<uint32_t> v; { std::lock_guard l(m); redo = false; tr.sd = sched; v = iv; tr.restart(); tr.pick = 0; hunt = seen = had = 0; best = -1; } if (halt) break;
        FrameLock fl(s, gain, v); err = fl.run([&](Shot &&x) { std::lock_guard l(m); const uint32_t n = bn++; if (q.size() > (shift == 999 ? 1u : 24u)) { dropped++; done.emplace(n, Item{n, nullptr, {}}); } else { q.push_back({n, std::make_shared<Shot>(std::move(x)), {}}); cv.notify_one(); } return !halt && !redo; }, [&] { return tr.out.exchange(0); }, [&] { return newgain.exchange(0); });   // no tx_period5: nothing is sent
        } while (redo && err.empty() && !halt);
      } catch (const std::exception &e) { err = e.what(); }
      if (!err.empty()) log("second adapter: " + err); }
    state = 3;
  }
  // The first supported adapter that is not the one in use.
  static bool find(wsdr::OpenOpts &o, int bus, const std::string &port) {
    libusb_context *c = nullptr; if (libusb_init(&c) < 0) return false; libusb_device **l = nullptr; const ssize_t n = libusb_get_device_list(c, &l); bool ok = false;
    for (ssize_t i = 0; i < n && !ok; i++) { libusb_device_descriptor d{}; if (libusb_get_device_descriptor(l[i], &d) != 0 || d.idVendor != wsdr::kRealtekVid || !wsdr::jaguar3_pid(d.idProduct)) continue; const std::string p = ports(l[i]); if (libusb_get_bus_number(l[i]) == bus && p == port) continue; o.pid = d.idProduct; o.bus = libusb_get_bus_number(l[i]); o.port = p; ok = true; }
    if (l) libusb_free_device_list(l, 1); libusb_exit(c); return ok;
  }
public:
  std::string chip; std::atomic<int> state{0}, gain{0x46}, dropped{0}; std::atomic<uint64_t> blocks{0}; std::atomic<float> level{0}, evm{0};   // state: 1 starting, 2 listening, 3 ended
  static std::string ports(libusb_device *d) { uint8_t b[8]; const int n = libusb_get_port_numbers(d, b, sizeof b); std::string p; for (int i = 0; i < n; i++) p += (i ? "." : "") + std::to_string(b[i]); return p; }
  SecondRx(const Tables &t, const Slots &s, std::vector<uint32_t> i, std::function<void(const std::string &)> lg, std::function<void(const ShotResult &)> o, std::function<bool()> v, std::function<bool(int)> u) : T(t), sched(s), log(std::move(lg)), out(std::move(o)), video(std::move(v)), useful(std::move(u)), iv(std::move(i)) { tr.sd = sched; tr.tx0 = &off; tr.firstslot = &off; }
  void replan(const Slots &s, std::vector<uint32_t> i) { std::lock_guard l(m); sched = s; iv = std::move(i); redo = true; calm = 1200; misses = 0; }   // another schedule, while it runs
  void start(int primary, int centre, int mix, int bus, const std::string &port) { for (int i = 0; i < 2; i++) work.emplace_back([this, mix] { decoder(mix); }); main = std::thread([=, this] { run(primary, centre, bus, port); }); }
  ~SecondRx() { halt = true; if (main.joinable()) main.join(); { std::lock_guard l(m); end = true; } cv.notify_all(); for (auto &t : work) t.join(); }
};
#endif
} // namespace avrx
