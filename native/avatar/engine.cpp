// SPDX-License-Identifier: GPL-2.0-only
// Labels in this file: [M] measured on one board or on recordings, [C] read from firmware code, [G] a guess (chosen, worked, nothing else compared).
// They are
// explained in docs/RESEARCH.md of AVATAR-SBC-VRX; the signal itself is described in docs/PORTING.md.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifdef AV_RADIO
#include <libusb.h>
// The adapter's driver offers no public way to the spur filter and to the power registers; its members are used directly rather than changing its
// source.
#define private public
#define protected public
#include "jaguar3/RtlJaguar3Device.h"
#undef private
#undef protected
#include "RadiotapBuilder.h"
#include "framelock_tx.h"
#include "logger.h"
#else
namespace avrx { struct Shot { uint32_t n = 0, arm5 = 0, corr = 0, skipped = 0; int parity = 0; float ship_us[2] = {0, 0}, end_us = 0; std::vector<uint64_t> w; }; }
#endif
#include "beacongen.h"
#include "bindflow.h"
#include "decoder.h"
#include "second.h"
#include "ear.h"
#include "engine.h"
#include "reply.h"
#include "sps.h"
#include "osd.h"
#include "telemetry.h"
namespace avrx {
using clk = std::chrono::steady_clock; using Bytes = std::vector<uint8_t>;
// 2304 points at 22.4 MS/s = 102.86 us. The VTX's frame is 7163.08 us = 35815.4 fifths [M]: kP0 only starts the tracker, kP0b is what the chip counts
// with.
static constexpr double kSym5 = 2304 / 22.4 * 5, kP0 = 35816, kP0b = 35815;    // symbol, nominal frame (fifths of a us)
// 17813: length of one beacon packet, start of the WiFi packet to the end of the beacon [M]. 288 beacons: 150 searching, then linked ones, of
// which the last 32 are repeated for ever. From 220 on, only every third frame gets one: the captures need the time.
static constexpr int kPacket = 17813, kBeacons = 288, kLoop = 256, kDivFrom = 220, kWords = 16384;
// [M] with this VTX and this adapter, about -25 kHz. Other pairs differ, so a search follows if it does not fit.
static constexpr int kShift = -2;                                              // the usual carrier shift of the VTX against the adapter (steps of 11 kHz)
struct Slot { int frame, block; };                                             // frame after the answered one, block 0..3
// When to call (every div-th frame) and which blocks to catch in between. The VTX repeats the four blocks of a frame in another order until it is called again.
struct Sched { int div; std::vector<Slot> s; };
// [M] USB 2 carries about four captures in three frames; a fifth makes them come late. Which blocks: chosen so that the repeats fill the gaps [M].
static const Sched kSched = {3, {{1, 0}, {1, 3}, {2, 3}, {0, 2}}};             // one adapter: USB 2 has room for four captures in three frames
static constexpr int64_t kPatience = 20000;                                     // the VTX scans ten channels: 2 to 11 s until it finds us (measured), then up to 2 s without a video block
// + 2 symbols: the burst begins with two header symbols, a block has 12.
static double slot_off(const Slot &a) { return (2 + 12 * a.block) * kSym5; }
static int64_t nowms() { return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count(); }
static std::string hex8(uint32_t v) { char b[9]; std::snprintf(b, sizeof b, "%08x", unsigned(v)); return b; }
static void priority(int p) { setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), p); }   // refused on a PC: no harm

// One antenna of a capture as samples.
static std::vector<cf> samples(const Shot &s, int a) {
  auto sx = [](uint64_t v) { return float(int32_t(uint32_t(v & 4095) << 20) >> 20); }; std::vector<cf> x(std::min<size_t>(s.w.size(), 16320)); cf m = 0; for (size_t i = 0; i < x.size(); i++) m += x[i] = {sx(s.w[i] >> (a ? 44 : 0)), sx(s.w[i] >> (a ? 32 : 12))};
  // The mean goes first: the adapter's own offset would look like a carrier.
  m /= float(std::max<size_t>(x.size(), 1)); for (cf &v : x) v -= m; return x;
}
// How strongly the start of each symbol repeats its end, 0..1, for symbols of scale times our length (.5: a 40 MHz signal, 2: a 10 MHz one).
static float repeats(const std::vector<cf> &x, double scale) {
  // 1.12 = 22.4 / 20: symbol lengths in samples of the adapter.
  const double sym = 2304 / 1.12 * scale; const int n = int(x.size()), lag = int(std::lround(2048 / 1.12 * scale)), cp = int(256 / 1.12 * scale); if (n < lag + 2 * sym) return 0;
  std::vector<std::complex<double>> c(size_t(n - lag) + 1); std::vector<double> e(c.size()); for (int i = 0; i < n - lag; i++) { c[i + 1] = c[i] + std::complex<double>(x[i] * std::conj(x[i + lag])); e[i + 1] = e[i] + .5 * (std::norm(x[i]) + std::norm(x[i + lag])); }
  double best = 0; for (int i = 0; i < int(sym); i++) { std::complex<double> a = 0; double b = 0; for (double j = i; j + cp <= n - lag; j += sym) { const int k = int(j); a += c[k + cp] - c[k]; b += e[k + cp] - e[k]; } best = std::max(best, std::abs(a) / std::max(b, 1e-9)); }
  return float(best);
}

// Tracks the VTX frame on the chip's clock and works out schedule corrections.
struct Tracker {
  // Tag 1 with 0: "no correction yet", the word the chip program starts with.
  double T = 0, P = kP0; bool have = false; int bad = 0; uint32_t word = 0x01000000; uint8_t tag = 1; std::atomic<uint32_t> out{0}; double err = 0, bias = 0; int locked = 0; Sched sd = kSched;
  uint32_t last = 0; int64_t base = 0; bool first = true; std::atomic<int64_t> *tx0, *firstslot; int pick = 0; int64_t fid = 0; bool ever = false;   /* without beacons of our own: which of the three frames, and the number of the frame at T */
 
  int64_t wide(uint32_t a) { if (first) { first = false; last = a; base = 0; } base += int32_t(a - last); last = a; return base; }
  void restart() { first = true; ever = false; fid = 0; have = false; word = 0x01000000; tag = 1; out = 0; locked = 0; }
  void add(const Shot &s, const ShotResult &r) {
    const double arm = double(wide(s.arm5));
    if (r.sync) {
      const double t = arm + r.sym0 * .25;                                     // when burst symbol 0 started
      if (!have) { if (ever) fid += std::llround((t - T) / kP0b); ever = true; T = t; P = kP0; have = true; bad = 0; }
      else { const double n = std::round((t - T) / P), e = t - T - n * P;
        // 200 = 40 us, 8 times [G]: a single wrong start must not move the schedule. .15 and .004 [G]: slow enough to smooth the jitter, quick enough
        // for the drift
        // between two crystals.
        if (std::abs(e) > 200) { if (++bad > 8) have = false; }
        else { bad = 0; fid += std::llround(n); T += n * P + .15 * e; if (n > 0) P += .004 * e / n; } }
    }
    if (!have || s.corr != word) return;                                       // wait until the last correction is in force
    const int kDiv = sd.div; const Slot &sl = sd.s[size_t(s.parity) % sd.s.size()]; double k = double((((sl.frame + pick - fid) % kDiv) + kDiv) % kDiv);
    // The sending slot itself says which frame was called; more certain than counting received ones.
    if (*tx0 >= 0 && *firstslot >= 0) { const int64_t id = int64_t(std::floor((T - double(*tx0)) / kP0b)) - *firstslot - kDivFrom; k = double((((sl.frame - id) % kDiv) + kDiv) % kDiv); }
    // + 17 (3.4 us) [G]: the capture begins just inside the block's first symbol. 25 = 5 us [G].
    const double want = T + k * P + slot_off(sl) + 17 + bias; err = std::remainder(want - arm, P * kDiv); locked = std::abs(err) < 25 ? locked + 1 : 0;
    // Never far backwards: the chip cannot start in the past, so it waits a whole round instead.
    int c = int(std::lround(err)); if (c == 0) return; if (c < -3000) c += int(P * kDiv);
    if (++tag == 0) tag = 1;
    word = uint32_t(tag) << 24 | (uint32_t(c) & 0xffffff); out = word;
  }
};

// Blocks back into sequence order (the VTX resends in another order); whole NAL units out, cut ones dropped.
struct Reorder {
  std::map<int64_t, Bytes> w; std::map<int64_t, Bytes> nt; std::function<void(const Bytes &)> note;   /* nt: the messages of blocks that have some; passed on in order, each block once */
  // 12 blocks = 3 frames, one round of kSched: a block missed so long will not be repeated. More would only add delay [G].
  int64_t next = -1, top = -1; Bytes b; bool sync = false; uint64_t got = 0, dup = 0, lost = 0; std::function<void(Bytes &&)> out; std::function<void()> gap; static constexpr int depth = 12;
  size_t npos(size_t i) const { for (; i + 3 <= b.size(); i++) if (!b[i] && !b[i + 1] && b[i + 2] == 1) return i; return size_t(-1); }
  // 2 MB without a start code: not video [G].
  void nal() { for (;;) { size_t a = npos(0); if (a == size_t(-1)) { if (b.size() > (1u << 21)) b.clear(); return; } if (!sync) { b.erase(b.begin(), b.begin() + long(a)); sync = true; a = 0; } size_t e = npos(a + 3); if (e == size_t(-1)) return; const size_t cut = e;
      // Zeros before the next start code belong to it, not to this unit [H.265, annex B].
      while (e > a + 4 && b[e - 1] == 0) e--; Bytes n{0, 0, 0, 1}; n.insert(n.end(), b.begin() + long(a) + 3, b.begin() + long(e)); b.erase(b.begin(), b.begin() + long(cut)); out(std::move(n)); } }
  void take(const Bytes &d) { got++; b.insert(b.end(), d.begin(), d.end()); nal(); }
  void push(int seq, const Bytes &d, const Bytes &user) {
    int64_t u = top < 0 ? seq : top + int8_t(uint8_t(seq - int(top & 255))); if (next < 0) next = u; if (u < next || w.count(u)) { dup++; return; } if (u > top) top = u; w[u] = d; if (!user.empty()) nt[u] = user;
    while (!w.empty()) { auto it = w.begin(); if (it->first != next) { if (top - next < depth) break; lost += uint64_t(it->first - next); b.clear(); sync = false; gap(); next = it->first; } if (auto n = nt.find(it->first); n != nt.end()) { if (note) note(n->second); nt.erase(nt.begin(), std::next(n)); } take(it->second); w.erase(it); next++; } }
};

// NAL units into whole pictures. Starts at a key frame, and after a hole goes on (a small fault beats a frozen picture).
struct Pictures {
  Bytes au, ps; bool key = false, any = false, started = false, sent = false; uint64_t pics = 0, keys = 0; int w = 0, h = 0; std::function<void(const Bytes &, bool, bool)> out;
  void flush() { if (!any) return; if (key && !ps.empty()) { if (!sent) { out(ps, false, true); sent = true; } started = true; } if (started) { pics++; keys += key; out(au, key, false); } au.clear(); any = key = false; }
  Bytes v[3];
  void nal(Bytes &&n) {
    // Types from H.265: 32-34 parameter sets, 35 picture start, 16-21 key pictures.
    if (n.size() < 7) return; const int t = (n[4] >> 1) & 63;
    if (t >= 32 && t <= 34) { flush(); v[t - 32] = n; if (t == 33) sps_size(n, w, h); if (t == 34 && !v[0].empty() && !v[1].empty()) { Bytes p; for (auto &x : v) p.insert(p.end(), x.begin(), x.end()); if (p != ps) { ps = p; sent = false; } } return; }
    if (t >= 35) { if (t == 35) flush(); return; }
    // The top bit after the two header bytes: "first slice of a picture" [H.265].
    if (n[6] & 0x80) flush();                                                  // first slice of a picture
    any = true; key |= t >= 16 && t <= 21; au.insert(au.end(), n.begin(), n.end());
  }
};

// Why there is no picture, looked at about once a second; a finding counts when it holds for three looks.
struct Health {
  int n = 0, cp = 0, sync = 0, ok = 0, nk = 0, same = 0; float ku = 0, rms = 0; int ant = 0; uint64_t pics = 0; std::shared_ptr<Shot> loud; std::string cand;
  bool add(const std::shared_ptr<Shot> &s, const ShotResult &r) {
    // .35 [G]: noise alone stays below it.
    n++; cp += r.cp >= .35f; sync += r.sync; if (r.kurt > 0) { ku += r.kurt; nk++; } for (auto &b : r.blocks) ok += b.ok;
    // 186 captures = 1 s with four in three frames.
    const float v = std::max(r.rms[0], r.rms[1]); if (v > rms) { rms = v; loud = s; ant = r.rms[1] > r.rms[0]; } return n >= 186;
  }
  std::string look(uint64_t p) {
    std::string c; const uint64_t was = std::exchange(pics, p);
    if (ok) c = p > was ? "" : "no_video";                                     // linked, but the blocks carry no pictures
    // 1.2 [computed]: QPSK points have kurtosis 1, 16QAM 1.32, 64QAM 1.38; noise moves all of them upwards.
    // A tenth of the captures [G]: fewer may be luck.
    else if (sync * 10 >= n) c = nk && ku / float(nk) < 1.2f ? "modulation" : "no_decode";   // BPSK/QPSK (also: the VTX does not take our connected beacons), or blocks that fail
    else if (cp * 10 >= n) c = "no_sync";                                      // our symbol length, unknown pilots or carrier too far off
    else { const auto x = loud ? samples(*loud, ant) : std::vector<cf>{}; const float a = repeats(x, .5), b = repeats(x, 2); c = std::max(a, b) < .35f ? "no_signal" : a > b ? "bandwidth_40" : "bandwidth_10"; }
    same = c == cand ? same + 1 : 1; cand = c; n = cp = sync = ok = nk = 0; ku = rms = 0; loud.reset(); return same >= 3 ? c : std::string();
  }
};

struct Engine::Impl {
  EngineConfig cfg; EngineOut o; std::vector<Bytes> beacons; struct Cmd { std::string name, reply; std::vector<Bytes> pk; int tries = 0; std::string req; int mid = 28; bool quiet = false; }; std::unique_ptr<Tables> T; std::string bad;
  std::thread main; std::atomic<bool> halt{false}, running{false};
  std::mutex sm; std::string state = "stopped", error, tel, telraw, cmdname, cmdstate, chip; int64_t telat = 0;   // under sm
  // ask_base: rate step of the running link, see pack().
  std::atomic<int> locked{0}, sent{0}, relinks{0}, gain{0}, cost_us{0}; std::atomic<int64_t> lastok{0}; std::atomic<int> nbpsk{0}, nvid{0}, missed{0}, stall{0}; std::atomic<int> ask_every{0}, ask_low{0}, ask_base{2}, want_power{0}, now_power{0}, max_power{0}; std::atomic<bool> more{false}; std::atomic<uint64_t> nrec{0}, nbytes{0}, nshot{0}, ndrop{0}, npics{0}, nlost{0}, ngot{0}; std::atomic<float> level{0}, evm{0};
  RadioTarget target; const ChanPlan *plan = find_channel(5839); std::string problem;   // target, plan: set while stopped; under sm: writing, and reading from outside
  enum { kOff, kWaiting, kFound, kFailed, kPartial }; std::atomic<int> bind{kOff}, width{0}, height{0}, layout{-1}; std::atomic<uint32_t> found{0}, seen{0}, heardg{0}, heardv{0}; std::atomic<bool> onair{false}; std::mutex bm; BindFlow flow;   // bm: flow. onair: beacons are really sent (not a replay)
  std::atomic<float> prefix{0}, kurt{0};
  uint64_t lb = 0, lr = 0, lp = 0, ls = 0; int64_t lt = 0; float mbit = 0, recs = 0, fps = 0, caps = 0;                                                             // rates for status()
  bool aim(const RadioTarget &t);
  // Pictures and log lines leave through a thread of their own: a slow taker cannot hold up receiving or sending. With the radio on, a jam throws pictures away until the next key frame; a replay waits.
  // 120 pictures = 2 s at 60 a second [G]: a taker that far behind will not catch up.
  struct Item { Bytes d; bool key = false, conf = false; std::string line; }; std::mutex om; std::condition_variable ocv, ofree; std::deque<Item> oq; std::thread othr; bool orun = false, oend = false, oskip = false; Bytes osets; std::atomic<uint64_t> odrop{0}; static constexpr size_t kJam = 120;
  // 1000 lines [G]: only so that memory cannot run full.
  void log(const std::string &s) { if (!o.log) return; { std::lock_guard l(om); if (orun) { if (oq.size() < 1000) oq.push_back({{}, false, false, s}); ocv.notify_one(); return; } } o.log(s); }
  void picture(const Bytes &b, bool key, bool conf) {
    if (!o.picture) return; std::unique_lock l(om); if (conf) osets = b;
    if (!since) ofree.wait(l, [&] { return oq.size() < kJam || halt || oend; });
    else if (oq.size() >= kJam) { std::deque<Item> k; for (auto &i : oq) if (!i.line.empty()) k.push_back(std::move(i)); else odrop += !i.conf; oq.swap(k); oskip = true; }
    // The parameter sets again before the key picture: they may be among what was thrown away.
    if (oskip && !conf) { if (!key) { odrop++; return; } oskip = false; oq.push_back({osets, false, true, {}}); }
    oq.push_back({b, key, conf, {}}); ocv.notify_one();
  }
  void out_start() { std::lock_guard l(om); oq.clear(); oend = oskip = false; orun = true; osets.clear(); odrop = 0; othr = std::thread([this] { std::unique_lock l(om); for (;;) { ocv.wait(l, [&] { return oend || !oq.empty(); }); if (oq.empty()) return; Item i = std::move(oq.front()); oq.pop_front(); ofree.notify_all(); l.unlock(); if (!i.line.empty()) o.log(i.line); else if (!halt) o.picture(i.d.data(), i.d.size(), i.key, i.conf); l.lock(); } }); }
  void out_stop() { { std::lock_guard l(om); oend = true; orun = false; } ocv.notify_all(); ofree.notify_all(); othr.join(); }
  void set(const std::string &s, const std::string &e = "") { { std::lock_guard l(sm); state = s; if (!e.empty()) error = e; } log("state " + s + (e.empty() ? "" : ": " + e)); }

  Impl(EngineConfig c, EngineOut out) : cfg(std::move(c)), o(std::move(out)) {
    try { T = std::make_unique<Tables>(cfg.tables); std::ifstream f(cfg.beacons, std::ios::binary); Bytes p(kPacket); while (f.read(reinterpret_cast<char *>(p.data()), kPacket)) beacons.push_back(p); if (beacons.size() != kBeacons) throw std::runtime_error("beacon file is damaged");
    } catch (const std::exception &e) { bad = e.what(); }
  }
  // Commands that are not in the file (values read from the VTX's program). "res:HEIGHT:FPS": camera command 8 with channel 0, width, height, frames. "txp:N": system command 0x35, N + 4 = dBm; small VTXs limit it themselves. The VTX keeps both.
  // [C] ff 5a 00: the head of the inner message. The first sum covers the head, the second the contents.
  static std::string inner(int type, int seq, const Bytes &pl) {
    Bytes p{0xff, 0x5a, 0, uint8_t(type), uint8_t(seq), uint8_t(seq >> 8), uint8_t(pl.size()), 0, 0, 0}; unsigned h = 0, s = 0; for (uint8_t b : p) h += b; for (uint8_t b : pl) s += b; p.push_back(uint8_t(h)); p.push_back(uint8_t(s)); p.push_back(uint8_t(s >> 8)); p.insert(p.end(), pl.begin(), pl.end()); return hexs(p);
  }
  // The settings of the VTX, by name ("4:10" = camera command 4 with 10). Numbers and values are those of the goggles' menu; the VTX does not check them, so this does. Not here on purpose: formatting, factory reset.
  static bool request(const std::string &name, int seq, Cmd &k) {
    int c = 0, v = 0, w = 0, n = 0; auto full = [&](const char *f, auto *...x) { n = 0; return std::sscanf(name.c_str(), f, x..., &n) == int(sizeof...(x)) && size_t(n) == name.size() && name.find_first_of(" \t\n+") == std::string::npos; };
    auto in = [&](std::initializer_list<int> l) { return std::find(l.begin(), l.end(), v) != l.end(); }; k = Cmd{}; k.name = name;
    // [M] all four sizes and rates tried on one VTX.
    if (full("res:%d:%d%n", &w, &v)) { if (!(w == 720 && v == 60) && !(w == 720 && v == 100) && !(w == 1080 && v == 60) && !(w == 1080 && v == 100)) return false; const int x = w == 720 ? 1280 : 1920;
      k.req = k.reply = inner(8, seq, {0, uint8_t(x), uint8_t(x >> 8), uint8_t(w), uint8_t(w >> 8), uint8_t(v)}); return true; }   // the live picture (channel 0)
    // [C] command 0x35 of the system part (type 4, mid 13). The values are the goggles' menu.
    if (full("txp:%d%n", &v)) { if (!in({10, 19, 21, 23, 24})) return false; k.mid = 13; k.req = inner(4, 0, {0x35, uint8_t(v), 0}); k.reply = inner(4, 0, {0x35, 0}); return true; }   // v + 4 = dBm; small VTXs limit it
    // [C] 0x61. [M] 0 switches standby on, so the value is turned round here.
    if (full("standby:%d%n", &v)) { if (!in({0, 1})) return false; k.mid = 13; k.req = inner(4, 0, {0x61, uint8_t(1 - v)}); k.reply = inner(4, 0, {0x61, 0}); return true; }   // 1: low power until armed (the VTX's own value is the other way round, measured)
    if (!full("%d:%d%n", &c, &v) || name != std::to_string(c) + ":" + std::to_string(v)) return false; bool ok = false;
    switch (c) {
      // Commands and their values: [C] the goggles' menu program. The VTX checks none of them [C], so nothing else may pass.
      case 1: ok = in({0, 1, 2}); break;                                       // scene: day, race, night
      case 2: ok = in({-10, -7, -3, 0, 3, 7, 10}); break;                      // exposure, tenths of EV
      case 3: case 4: case 25: case 26: ok = v >= 1 && v <= 10; break;         // saturation, sharpness; the same for the VTX's own recording
      // [M] 3000 K makes the picture bluer: the number is the light's colour, not the picture's.
      case 5: ok = v == 0 || (v >= 3000 && v <= 7500); break;                  // white balance: 0 automatic, else kelvin
      case 6: ok = in({0, 180}); break;                                        // rotation
      case 7: ok = in({0, 1, 2}); break;                        // 4:3, 16:9, 4:3 full
      case 9: case 10: case 13: ok = v == 0; break;                            // recording in the VTX: start, stop; 13 does nothing (test)
      case 11: case 21: case 23: case 24: case 29: case 31: ok = in({0, 1}); break;   // recording: loop, stabilisation, format, colours; ISO mode; anti-flicker
      // Shutter and ISO: [C] the lists in the goggles' menu program. The slow ones were not all tried.
      case 19: ok = in({0, 60, 80, 100, 120, 160, 200, 240, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000}); break;   // shutter 1/v s, 0 automatic
      case 20: ok = in({0, 100, 200, 400, 800, 1600, 3200, 6400, 8000, 10000, 12800, 16000, 20000, 25600, 51200}); break;   // highest ISO, 0 automatic
      case 22: ok = in({5, 10, 30, 255}); break;                               // minutes per recording file, 255 one file
      case 27: case 28: ok = v >= 0 && v <= 3; break;                          // noise reduction 3D, 2D: off, low, mid, high
    }
    if (!ok) return false; k.req = k.reply = inner(c, seq, {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}); return true;
  }
  // The frame around it, 10 bytes per beacon. Any thread.
  std::mutex mm; std::shared_ptr<const BeaconMaker> amk; double amk_off = 0; std::atomic<int> cseq{0};
  bool pack(Cmd &k, const Bytes &body) {
    std::shared_ptr<const BeaconMaker> mk; { std::lock_guard l(mm); if (!plan) return false; if (!amk || amk_off != plan->beacon_off_hz) { amk = std::make_shared<BeaconMaker>(plan->beacon_off_hz); amk_off = plan->beacon_off_hz; } mk = amk; }
    const size_t n = body.size(); Bytes u{0xff, 0x5a, 0x0f, uint8_t(n), uint8_t(n >> 8)}; unsigned h = 0, s = 0; for (uint8_t x : u) h += x; u.push_back(uint8_t(h)); for (uint8_t x : body) s += x; u.insert(u.end(), body.begin(), body.end()); u.push_back(uint8_t(s)); u.push_back(uint8_t(s >> 8));
    // Rate steps: 2 QPSK, 3 16QAM, 4 64QAM [M]. Commands ask for 4 also while the link is on 3; they are too few for the VTX to change its rate [G].
    BeaconPlan b = beacon_plan(found ? uint32_t(found) : target.vtx); b.mcs = ask_base == 2 ? 2 : 4; k.pk.clear();
    // 10 bytes: what a beacon has left besides its own fields [M]. div(): one piece per call, in the order of the calls. at - 150: the number since the
    // first linked beacon.
    for (size_t i = 0, q = 0; i < u.size(); i += 10, q++) { const size_t m = std::min<size_t>(10, u.size() - i); Bytes e{uint8_t(m << 2)}; e.insert(e.end(), u.begin() + long(i), u.begin() + long(i + m)); const int at = kLoop + div() * int(q); Bytes x = mk->packet(beacon_message(b, BeaconKind::Connected, at, at - 150, e)); if (x.empty()) return false; k.pk.push_back(std::move(x)); }
    return true;
  }

  // ---- what is sent: the proven files for the known VTX on 5839, made here for anything else ----
  // Everything that was only ever tested with this one set stays on it; for the rest the search is wider from the start.
  static bool usual(const RadioTarget &t) { const RadioTarget d; return t.channel_mhz == d.channel_mhz && t.vtx == d.vtx && t.goggles == d.goggles && !t.bind && t.own_search <= 0; }
  BeaconPlan beacon_plan(uint32_t vtx) const { BeaconPlan b; b.channel_mhz = plan->channel_mhz; b.beacon_off_hz = plan->beacon_off_hz; b.vtx = vtx; b.goggles = target.goggles; b.search_known = target.own_search != 0; return b; }

  // ---- decoding: captures in, pictures and messages out ----
  std::mutex m; std::condition_variable cv; std::deque<std::shared_ptr<Shot>> q; struct Done { std::shared_ptr<Shot> s; ShotResult r; std::optional<Reply> a; int shift = 0; bool full = false; }; std::map<uint32_t, Done> done; bool end = false; uint32_t next = 0, bn = 0;
  std::vector<std::thread> workers; std::atomic<int64_t> tx0{-1}, first{-1}; Tracker tr; Reorder ro; Osd osd; Pictures pic; std::atomic<int> shift{kShift}, newgain{0}; std::atomic<bool> wide{false}, busy{false}, reading{false}; int idle = 0, gwait = 0; bool hunt = false; int64_t since = 0; std::map<int, int> votes; uint32_t fulln = 0, fulls = 0; Health hl; std::vector<float> lv;
  std::mutex cm; std::shared_ptr<Cmd> cmd; bool linkset = false;   /* the beacons for this target exist */ std::string lastmsg;   // cm: cmd, ready (the commands for this target)
  // 29 bytes, type 1 [C]: the VTX's first answer; [M] in the linked video the same record comes again and again.
  void whose(const Bytes &p) {                                                 // the VTX names itself and its goggles in the linked video, too: the same record as its first answer
    auto id = [&](size_t i) { return uint32_t(p[i]) << 24 | uint32_t(p[i + 1]) << 16 | uint32_t(p[i + 2]) << 8 | p[i + 3]; }; const uint32_t g = id(3), v = id(7); if (seen.exchange(v) != v) log("picture from VTX " + hex8(v) + ", its goggles " + hex8(g)); if (bind == kWaiting) { std::lock_guard l(bm); flow.reply(nowms(), g, v); }
  }
  // After a change of the picture size the VTX says so (04, two words, width, height, frames, ..., a number) and sends no video until the receiver answers 08 and that number.
  void new_size(const Bytes &p) {
    // Offsets from the end and from 9: [C], and [M] in all four sizes. 16 .. 8192: only to refuse garbage.
    auto u32 = [&](size_t i) { return uint32_t(p[i]) | uint32_t(p[i + 1]) << 8 | uint32_t(p[i + 2]) << 16 | uint32_t(p[i + 3]) << 24; }; const uint32_t w = u32(9), h = u32(13), n = u32(p.size() - 4); if (w < 16 || w > 8192 || h < 16 || h > 8192 || !plan) return;
    // Nothing of ours may be under way: only one command at a time travels, and the size must not wait behind a long one.
    { std::lock_guard l(cm); if (cmd && !cmd->quiet) return; }
    // [M] without this 08 the VTX sends no video after a change of size.
    auto k = std::make_shared<Cmd>(); k->name = "size"; k->quiet = true; k->reply = "-"; if (!pack(*k, {8, uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16), uint8_t(n >> 24)})) return;
    log("the VTX announces " + std::to_string(w) + "x" + std::to_string(h) + ", confirming"); std::lock_guard l(cm); if (!cmd || cmd->quiet) cmd = k;
  }
  void message(const Bytes &p) {
    // 0x0e is the running status (several a second): too much for a log.
    const std::string h = hexs(p); if (h == lastmsg) return; lastmsg = h; if (std::getenv("AVMSG") && !(p.size() > 1 && p[1] == 0x0e)) log("message " + h); const std::string t = status_line(p); if (!t.empty()) { std::lock_guard l(sm); tel = t; telat = nowms(); }
    // 40 .. 80 [G]: only messages of about the right length.
    if (p[0] == 4 && p.size() >= 40 && p.size() <= 80) new_size(p);
    std::shared_ptr<Cmd> c; { std::lock_guard l(cm); if (cmd && cmd->tries && h.find(cmd->reply) != std::string::npos) { c = cmd; cmd.reset(); } }
    if (c) { { std::lock_guard l(sm); cmdstate = "done"; } log("command " + c->name + " answered after " + std::to_string(c->tries) + " tries"); }
  }
  void adapt(const ShotResult &r, bool full) {
    bool ok = false; for (auto &b : r.blocks) ok |= b.ok;
    // 1.5, .8, 2, 4 and 400 [G]. 400 captures = 2 s without a block: then every shift is allowed again.
    const double at = double(r.cfo) * 2048 / 22.4e6; if (ok) { idle = 0; if (std::abs(at - shift) < 1.5) wide = false; if (r.shift != shift && std::abs(at - shift) > .8 && ++votes[r.shift] >= (full ? 2 : 4)) { shift = r.shift; votes.clear(); log("carrier shift " + std::to_string(r.shift)); } } else if (++idle > 400) { idle = 0; wide = hunt || !wide; votes.clear(); }
    if (gwait > 0) { gwait--; return; } if (r.rms[0] > 0) lv.push_back(std::max(r.rms[0], r.rms[1])); if (lv.size() < 40) return;
    // 40 captures, the 30th by size: near the strongest, since captures between bursts are weak. 200 [G]: far below the converter's 2048, so nothing
    // clips.
    std::nth_element(lv.begin(), lv.begin() + 30, lv.end()); level = lv[30]; const float db = 20 * std::log10(lv[30] / 200); lv.clear();
    // .7 [G]: one gain step is a little less than 1 dB in what we measure. 24 captures: until the new gain shows.
    const int g = std::clamp(gain + int(std::lround(db * .7f)), 0x38, 0x54); if (std::abs(db) > 2.5f && g != gain) { gain = g; newgain = g; gwait = 24; }   // below 0x38 our own packets stop leaving
  }
#ifdef AVRX_DEAF   /* tests: from the n-th to the m-th capture the first adapter decodes nothing */
  static bool deaf(uint64_t n) { static int a = 0, b = 0; if (!b) std::sscanf(std::getenv("DEAF") ? std::getenv("DEAF") : "1:1", "%d:%d", &a, &b); return n >= uint64_t(a) && n < uint64_t(b); }
#endif
  void emit(const Done &dn) {                                                  // in capture order, under m. bias: the ID sits in one block of the answer, a different one in each run; the schedule sees 0, 2, 3 and, a block earlier, 1, 2
    const Shot &sh = *dn.s;
#ifdef AVRX_DEAF
    ShotResult cut = dn.r; if (deaf(nshot)) cut.blocks.clear(); const ShotResult &r = cut;
#else
    const ShotResult &r = dn.r;
#endif
    // 400 ms and one block earlier [G]: long enough for the capture to settle on either half.
    // 1.2: see Health.
    tr.bias = bind == kWaiting && nowms() / 400 % 2 ? -12 * kSym5 : 0; tr.add(sh, r); locked = tr.locked; adapt(r, dn.full); nshot++; prefix = r.cp; if (r.sync) layout = r.layout; if (r.kurt > 0) { kurt = r.kurt; if (r.sync) (r.kurt < 1.2f ? nbpsk : nvid)++; }
    if (bind == kWaiting) {
      if (dn.a && dn.shift != shift) { shift = dn.shift; log("carrier shift " + std::to_string(dn.shift) + " from the answer"); }
      bool ok = false; for (auto &b : r.blocks) ok |= b.ok; std::lock_guard l(bm); const int64_t t = nowms(); if (r.sync) flow.signal(t); if (ok) flow.video(t); if (dn.a) { auto &sn = flow.seen; const bool neu = !sn.count(dn.a->vtx); flow.reply(t, dn.a->goggles, dn.a->vtx); if (neu && sn.count(dn.a->vtx)) log("answer from VTX " + hex8(dn.a->vtx) + ", its goggles " + hex8(dn.a->goggles)); }
      bindlook(t);
    }
    // 29 and 1: the VTX's own record, see whose().
    for (auto &b : r.blocks) if (b.ok) { evm = b.evm; if (!b.rec.user.empty()) user_messages(b.rec.user, [&](const Bytes &p) { if (p.size() == 29 && p[0] == 1) whose(p); message(p); }); lastok = nowms(); nrec++; if (!target.second || !shares.known(b.rec.seq)) nbytes += uint64_t(b.rec.len); ro.push(b.rec.seq, b.rec.data, b.rec.user); }
    if (target.second) for (auto &b : r.blocks) if (b.ok) shares.add(b.rec.seq, 1);
    nlost = ro.lost; ngot = ro.got; npics = pic.pics; width = pic.w; height = pic.h;
    // Before the VTX has been found there is nothing to complain about; a wrong bandwidth is the one thing that will never get better by itself.
    if (hl.add(dn.s, r)) { std::string c = hl.look(pic.pics), was; if (since && nowms() - std::max(since, int64_t(lastok)) < kPatience && c != "no_video" && c.rfind("bandwidth", 0)) c.clear(); { std::lock_guard l(sm); was = std::exchange(problem, bind == kWaiting ? "" : c); } if (!c.empty() && c != was) log("problem " + c); }
  }
  // Both antennas are given: the answer may come from either.
  std::optional<Reply> find_reply(ReplyDecoder &d, const Shot &s, int &sh) const { const auto x = samples(s, 0), y = samples(s, 1); auto a = d.decode(x.data(), y.data(), x.size(), plan->video_off_hz); if (a) sh = int(std::lround(d.info.cfo_hz * 2048 / 22.4e6)); return a; }
  // Steps of the binding, under bm: time passes, and what has become of it. The steps run only while beacons go out.
  void bindlook(int64_t t) {
    flow.tick(t); if (bind != kWaiting) return;
    if (flow.step == BindFlow::Done) { found = flow.id; bind = kFound; log("bound VTX " + hex8(flow.id) + (flow.note.empty() ? "" : " (" + flow.note + ")")); }
    else if (flow.step == BindFlow::Partial) { bind = kPartial; log(std::string("binding stopped after step ") + flow.letter() + " as asked, VTX " + hex8(flow.id)); }
    else if (flow.step == BindFlow::Failed) { bind = kFailed; log(std::string("binding failed in step ") + flow.letter() + ": " + flow.note); }
    else if (flow.letter() != bstep) { bstep = flow.letter(); log(std::string("binding step ") + char(bstep)); }
  }
  std::atomic<char> bstep{0};
  // 48 captures = a quarter of a second [G]: older ones are too late to be shown.
  void push(Shot &&x) { auto sh = std::make_shared<Shot>(std::move(x)); std::lock_guard l(m); sh->n = bn++; if (q.size() > 48) { ndrop++; done.emplace(sh->n, Done{sh, {}}); } else { q.push_back(sh); cv.notify_one(); } }
  void begin(int64_t t0 = 0) {                                                // t0: when the radio started, 0 = a replay
    end = false; since = t0; out_start(); next = bn = 0; q.clear(); done.clear();  tr.sd = plan1; tr.tx0 = &tx0; tr.firstslot = &first; tx0 = first = -1; tr.restart(); ro = Reorder{}; osd.reset(); ro.note = [this](const Bytes &u) { user_messages(u, [this](const Bytes &p) { if (p.size() > 2 && p[0] == 0x20 && p[1] == 0x42) osd.feed(&p[2], p.size() - 2, nowms()); }); }; pic = Pictures{}; pic.out = [this](const Bytes &b, bool k, bool c) { picture(b, k, c); };
    // 0x3c to begin with [G]: works from the first capture on at a desk's distance and does not stop our own packets [M].
    ro.out = [this](Bytes &&n) { pic.nal(std::move(n)); }; ro.gap = [] {}; shift = kShift; hunt = !usual(target); wide = hunt; idle = gwait = 0; votes.clear(); fulln = fulls = 0; shares = Shares{}; hl = Health{}; found = seen = heardg = heardv = 0; bind = target.bind ? kWaiting : kOff; onair = false; if (target.bind) { std::lock_guard l(bm); flow.start(nowms(), target.goggles, target.bind_until); bstep = 0; } width = height = 0; layout = -1; prefix = kurt = 0; lv.clear(); lastmsg.clear(); gain = 0x3c; newgain = 0; sent = relinks = missed = stall = 0; nrec = nbytes = nshot = ndrop = npics = nlost = ngot = 0; lastok = 0; busy = reading = false;
    { std::lock_guard l(sm); lt = 0; lb = lr = lp = ls = 0; tel.clear(); error.clear(); problem.clear(); cmdname.clear(); cmdstate.clear(); telat = 0; } { std::lock_guard l(cm); cmd.reset(); linkset = false; }
    for (int i = 0; i < std::max(1, cfg.threads); i++) workers.emplace_back([this] { priority(-4); auto d = std::make_unique<Decoder>(*T); std::unique_ptr<ReplyDecoder> rd; d->mix20 = int(std::lround(plan->video_off_hz / 1e6)); std::unique_lock l(m);
      // 5 captures apart and never two at once: with all threads searching, the running video would wait.
      // 16320: see decoder.h. 999 = "all shifts".
      for (;;) { cv.wait(l, [&] { return end || !q.empty(); }); if (end) return; auto sh = q.front(); q.pop_front(); const bool calm = q.size() < 6, full = wide && !(bind == kWaiting && bstep < 'e') && sh->n >= fulln && sh->n % 4 == fulls % 4 && !busy.exchange(true); if (full) { fulln = sh->n + 5; fulls++; } l.unlock(); Done dn{sh, {}}; dn.full = full; d->lock_shift = dn.full ? 999 : int(shift);   /* all shifts take 30 ms on a PC: about one in 5, the four slots of the schedule in turn, never two at once */ const auto t = clk::now(); dn.r = d->shot(sh->w.data(), 16320); if (dn.full) busy = false;
        // 18 steps = 197 kHz: more than two crystals should differ [G].
        if (bind == kWaiting && dn.r.cp >= .35f && (calm || !reading.exchange(true))) { if (!rd) { rd = std::make_unique<ReplyDecoder>(); rd->max_shift = 18; } dn.a = find_reply(*rd, *sh, dn.shift); if (!calm) reading = false; }   // 10 to 40 ms on a PC: with a long queue one at a time, but never none
        const int us = int(std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - t).count()); cost_us = cost_us ? (cost_us * 31 + us) / 32 : us; l.lock(); done.emplace(sh->n, std::move(dn));
        for (auto it = done.begin(); it != done.end() && it->first == next; it = done.erase(it), next++) emit(it->second); } });
  }
  void finish() { { std::lock_guard l(m); end = true; } cv.notify_all(); for (auto &t : workers) t.join(); workers.clear(); out_stop(); }

  void replay(const std::string &path, bool loop) {
    // 5372 us = 7163 * 3 / 4.
    FILE *f = std::fopen(path.c_str(), "rb"); if (!f) { set("error", "cannot open the recording"); return; } begin(); set("replay"); { std::ifstream g(path + ".osd", std::ios::binary); const Bytes o((std::istreambuf_iterator<char>(g)), {}); osd.feed(o.data(), o.size()); }   /* tests: an OSD to go with the recording */ auto t = clk::now(); constexpr auto step = std::chrono::microseconds(5372);   // four captures in three frames
    // 32 waiting [G]: enough work for all threads, not enough to fill the memory.
    for (uint32_t i = 0; !halt; i++) { Shot s; s.w.resize(kWords); if (std::fread(s.w.data(), 8, kWords, f) != kWords) { if (!loop || i == 0) break; std::rewind(f); i = uint32_t(-1); continue; } push(std::move(s)); t += step; if (!getenv("AV_FAST")) std::this_thread::sleep_until(t); else for (;;) { { std::lock_guard l(m); if (q.size() < 32) break; } std::this_thread::sleep_for(std::chrono::microseconds(200)); } }
    std::fclose(f); for (int i = 0; i < 100 && !halt; i++) { { std::lock_guard l(m); if (next == bn) break; } std::this_thread::sleep_for(std::chrono::milliseconds(20)); } finish();
  }
  Shares shares;   // under m
  // Two adapters may share the slots: a call every second frame, and each catches three of the eight blocks sent until the next one. More video fits, but then one alone has only half.
  Sched plan1 = kSched, plan2 = kSched; std::atomic<bool> sharing{false}, automore{true};   // plans: only the radio's thread
  // 2 and 3 frames between calls: see kSched and share().
  int div() const { return sharing ? 2 : 3; }
  // [M] with both plans together 0.5 % of the blocks are missed by both; the order of the repeats leaves about 6 % that both catch.
  void share(bool on) { sharing = on; plan1 = on ? Sched{2, {{1, 0}, {1, 3}, {2, 1}}} : kSched; plan2 = on ? Sched{2, {{1, 1}, {2, 0}, {2, 3}}} : kSched; quality(more); }
  // [M] normal 1.3 Mbit/s; 6:2 on step 3 gives 3 to 4 at 59 pictures/s; 3:3 on step 4 gives 7 to 8.7, but with dropouts of 5 to 8 s (looks like the VTX
  // restarting itself [G]). Step 5 is outside what the decoder reads (docs/PORTING.md).
  void quality(bool m) { if (!automore) return; more = m; ask_base = m ? 3 : 4; ask_low = m && !sharing ? 2 : 0; ask_every = m ? sharing ? 5 : 6 : 0; }   // measured: 5:0 on step 3 with shared slots 8 Mbit/s (2 min, no dropout); 6:2 for one adapter
  static std::vector<uint32_t> intervals(const Sched &p) { std::vector<uint32_t> iv; for (size_t i = 0; i < p.s.size(); i++) { const Slot &a = p.s[i], &b = p.s[(i + 1) % p.s.size()]; double d = ((b.frame - a.frame + p.div) % p.div) * kP0 + slot_off(b) - slot_off(a); if (d <= 0) d += p.div * kP0; iv.push_back(uint32_t(std::lround(d))); } return iv; }
#ifdef AVRX_TWO
  std::unique_ptr<SecondRx<Tracker, Sched>> rx2;   // under sm: made, removed, read from outside
  void second(const ShotResult &r) {                                           // blocks of the second adapter; the first one's come through emit
    // A number the first adapter had already is not counted again, or the bitrate would be shown too high.
    std::lock_guard l(m); for (auto &b : r.blocks) if (b.ok) { lastok = nowms(); const bool fresh = !shares.known(b.rec.seq); if (fresh) nbytes += uint64_t(b.rec.len); shares.add(b.rec.seq, 2); if (fresh && !b.rec.user.empty()) user_messages(b.rec.user, [&](const Bytes &p) { message(p); }); ro.push(b.rec.seq, b.rec.data, b.rec.user); }
  }
#endif
#ifdef AV_RADIO
  void radio(int fd);
#endif
};

#ifdef AV_RADIO
struct LogBuf : std::streambuf { std::function<void(const std::string &)> f; std::string s; int overflow(int c) override { if (c == '\n') { f(s); s.clear(); } else if (c >= 0) s += char(c); return c; } };
void Engine::Impl::radio(int fd) {
  share(false); set("starting"); begin(nowms()); std::string err; auto lg = std::make_shared<Logger>(); lg->set_level(Logger::Level::Warn);   /* else a line for every packet */ int faults = 0; std::atomic<bool> txend{false}; std::thread tx;
  // [M] the PC gets captures up to milliseconds late when it is busy, never early.
  std::mutex tm; int64_t chip5 = -1, ahead = 0; clk::time_point chipt; std::atomic<int> starts{0};   // chip time since the first slot of the newest capture, and when that came in. ahead: chip time minus ours; captures come late at times, never early, so the largest counts
  // / 200: nanoseconds to fifths of a microsecond.
  auto ours = [] { return int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now().time_since_epoch()).count() / 200); };
  std::vector<Bytes> PK, PKn, PQ, PQn;   /* PQ: the 32 loop beacons asking for rate step 5, then 3, then 2 (see quality) */ std::atomic<bool> linkready{false}; std::mutex qm; struct Ahead { int64_t n; BindFlow::Want w; Bytes p; }; std::deque<Ahead> sq; std::atomic<int64_t> nowat{0}; std::thread feed; std::string ferr;   // PKn: the link beacons made after binding; sq: beacons for the binding steps waiting to be sent, with their numbers
  try {
    // MCS7, 40 MHz, short guard: the only setting whose waveform comes near enough to a beacon [M]; HT20 failed, one of its pilots lies inside the
    // beacon.
    auto wrap = [](const Bytes &b) { auto h = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/40/SGI"), true); h.insert(h.end(), b.begin(), b.end()); return h; };
    auto prepare = [&](uint32_t vtx, std::vector<Bytes> &o, std::vector<Bytes> &q) { const bool file = target.own_search <= 0 && target.goggles == RadioTarget{}.goggles && usual({plan->channel_mhz, vtx}); const BeaconPlan b = beacon_plan(vtx); const auto k = file ? beacons : make_link_beacons(b, cfg.threads);
      // 32 and 150: see kPacket.
      if (k.size() != kBeacons) throw std::runtime_error("the beacons could not be made"); o.clear(); for (auto &p : k) o.push_back(wrap(p)); q.clear(); for (int step : {5, 3, 2}) { BeaconPlan h = b; h.mcs = step; std::vector<BeaconMessage> ms; for (int j = 0; j < 32; j++) ms.push_back(beacon_message(h, BeaconKind::Connected, kLoop + j, kLoop + j - 150)); const auto x = make_packets(h, ms, cfg.threads); if (x.size() != 32) throw std::runtime_error("the beacons could not be made"); for (auto &y : x) q.push_back(wrap(y)); } std::lock_guard l(cm); linkset = true; };
    if (!target.bind && !target.listen) prepare(target.vtx, PK, PQ);
    // set_cap(4), offset 1 (the main channel is the lower half): as in the wifi-sdr project's own captures.
    wsdr::OpenOpts oo; oo.pid = wsdr::kPid8812eu; oo.channel = wifi_primary(plan->wifi_centre_mhz); oo.bw = 40; oo.offset = 1; oo.thermal_track = false; oo.sys_fd = fd; wsdr::Session s(lg);
    // Asked here again, right before the adapter is opened: nothing that is wrong further up may put it on a forbidden frequency.
    if (oo.bw != 40 || oo.offset != 1 || !tuning_allowed(wifi_centre(oo.channel))) throw std::runtime_error("this frequency is not allowed, nothing was sent");
    s.open(oo); s.reg().set_cap(4); { std::lock_guard l(sm); chip = s.chip(); }
    auto *dev = dynamic_cast<RtlJaguar3Device *>(s.radio()); if (!dev) throw std::runtime_error("this adapter is not an RTL8812EU"); auto &io = dev->_device;
    struct Join { std::atomic<bool> &e; std::thread &a, &b; ~Join() { e = true; if (a.joinable()) a.join(); if (b.joinable()) b.join(); } } threads{txend, tx, feed};   // whatever is thrown below: both threads end before what they use, the session above all
    if (const uint8_t cc = uint8_t(oo.channel + 2); jaguar3::RadioManagementJaguar3::is_spur_combo_8822e(cc, CHANNEL_WIDTH_40)) dev->_radioManagement.spur_eliminate_8822e(0, CHANNEL_WIDTH_40);   // 5795: WiFi's own notch and filter settings off, as on 5830
    { const int c = dev->GetTxPowerState().ofdm_index; max_power = c > 0 && c < 128 ? c : 0; } now_power = 0;
    // Lowest power first, and read back. Everything after this line can send.
    dev->SetTxPower(0); if (dev->GetTxPowerState().ofdm_index > 0) throw std::runtime_error("the adapter did not accept its lowest power, nothing was sent");
    // [M] the captures are written into the upper half of the memory that also holds packets to send, from page 1024 on. With the usual limit our
    // packets were
    // overwritten. 1008 leaves 16 pages between; 64 pages for each of the three other queues. The order of the writes is the driver's own.
    { const uint16_t bd = 1008, pub = bd - 64 * 3 - 1; io.rtw_write16(0x0240, pub); io.rtw_write32(0x022C, io.rtw_read32(0x022C) | 1u << 31); io.rtw_write16(0x0204, bd); io.rtw_write16(0x0424, bd); io.rtw_write16(0x0206, bd); io.rtw_write16(0x0456, bd);   // TX pages 0..1007: the capture ring starts at 1024
      // Bit 0: "build the page list", cleared by the chip when done. 1000 reads are some 100 ms [G].
      io.rtw_write8(0x0208, io.rtw_read8(0x0208) | 1); int n = 1000; while ((io.rtw_read8(0x0208) & 1) && --n) {} if (!n) throw std::runtime_error("TX page list failed"); }
    // The window for the random waiting time to 0, in all four queues [802.11 calls it CW]: otherwise the packet leaves up to milliseconds late.
    for (uint32_t a : {0x500u, 0x504u, 0x508u, 0x50cu}) { const uint32_t v = io.rtw_read32(a); io.rtw_write32(a, v & 0xffff00ffu); }
    if (target.listen) {                                                       // the goggles' and the VTX's ID, from the goggles' beacons; ends with the VTX's
      // lastv: only a VTX heard twice counts, a linked beacon may be the last one before the goggles are switched off [G].
      set("listening"); uint32_t lastv = 0; while (!halt) { err = listen(s, plan->beacon_off_hz, [&](const Heard &h) { if (heardg.exchange(h.goggles) != h.goggles) { lastv = 0; log("goggles heard"); } if (!h.linked || h.vtx == 0xffffffffu || h.vtx == 0) return true; if (lastv != h.vtx) { lastv = h.vtx; return true; } if (!heardv.exchange(h.vtx)) log("they are linked with a VTX"); return false; }, [&] { return !halt; }); if (heardv) err.clear(); if (heardv || ++faults > 5) break; if (!err.empty()) log("stream fault: " + err); }
      finish(); if (!halt && !err.empty()) set("error", err); return;
    }
    if (target.guard) {                                                          // two senders with one ID would disturb each other
      // 2500: see engine.h, `guard`.
      set("checking"); const int64_t until = nowms() + 2500; bool ours = false; err = listen(s, plan->beacon_off_hz, [&](const Heard &h) { ours |= h.goggles == target.goggles; return !ours; }, [&] { return !halt && nowms() < until; }); if (ours) throw std::runtime_error("your goggles are on. Switch them off, then start again");
      if (!err.empty()) throw std::runtime_error("could not check whether goggles are on (" + err + "), nothing was sent"); since = nowms();
    }
    // Binding: beacons of the present step with a running number and clock, made a little ahead; once bound, the usual ones for that VTX.
    if (target.bind) feed = std::thread([&] { const BeaconMaker mk(plan->beacon_off_hz); int64_t at = 0, from = 0; BindFlow::Want w{}; bool any = false; while (!halt && !txend) {
      if (bind == kFound) { try { prepare(found, PKn, PQn); linkready = true; } catch (const std::exception &e) { ferr = e.what(); txend = true; } return; }
      // + 4 slots: these are being sent already or will be before new ones are ready [G].
      BindFlow::Want nw; { std::lock_guard l(bm); nw = flow.want(); } size_t have; { std::lock_guard l(qm); if (!any || !(nw == w)) { if (any) { sq.clear(); at = nowat + 4; } any = true; w = nw; from = at; } if (at < nowat) at = nowat + 4; have = sq.size(); }   // a slow phone leaves slots empty but never falls behind
     
      // 100 beacons = .7 s ahead [G]: enough for a slow phone, short enough for a new step to begin soon.
      if (have > 100) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
      BeaconPlan b = beacon_plan(w.vtx); b.pair = w.pair; b.binding = true; b.search_known = w.vtx != BindFlow::kAny;
      // 16 at a time [G]: then look again whether the step has changed.
      for (int k = 0; k < 16 && !halt && !txend; k++) { auto q = mk.packet(w.connected ? beacon_message(b, BeaconKind::Connected, int(at), int(at - from)) : beacon_message(b, BeaconKind::Search, int(at))); if (q.empty()) { ferr = "the beacons could not be made"; txend = true; return; } std::lock_guard l(qm); sq.push_back({at++, w, wrap(q)}); } } });
    set("linking");
    // Sender: queues one packet in the closed part of each slot; the chip opens the gate at the slot start.
    // 20 failed sends = .15 s [G].
    tx = std::thread([&] { priority(-16); constexpr int64_t kTx5 = 35815; int bad = 0, run = -1; unsigned asked = 0; int64_t lasts = -1, f0 = -1, cs = -1, bt = -1; bool searching = target.bind, quick = true;   /* quick: not between a binding and the first usual relink */ while (!halt && !txend) {
      int64_t now5 = -1; { std::lock_guard l(tm); if (chip5 >= 0) now5 = ours() + ahead; if (run != starts) { run = starts; lasts = f0 = -1; } }   // the capture was restarted: link again from the start
      // The chip opens the gate for 1.6 ms at the start of a slot (framelocktx8822c.S), so a packet must be there before the next start and must not
      // arrive
      // while the last one is leaving: 1.7 to 5.6 ms after the start. [M] the PC is 60 to 120 us late, at times 2 ms.
      const int64_t sl = now5 / kTx5, ph = now5 % kTx5; if (now5 < 0 || sl <= lasts || ph < 8500 || ph > 28000) { std::this_thread::sleep_for(std::chrono::microseconds(100)); continue; }
      if (lasts >= 0 && sl > lasts + 1) missed += int(sl - lasts - 1); lasts = sl;
      // + 32: at least one whole round of the loop lies behind, so that nothing meant for the start of a link is sent.
      if (searching && linkready) { searching = false; PK.swap(PKn); PQ.swap(PQn); quick = false; f0 = sl - (kBeacons + 32 + (sl - f0) % 32); first = f0; cs = -1; log("bound, going on with the usual beacons"); }   // straight into the loop, the frame counter runs on
      if (searching) {
        BindFlow::Want w; { std::lock_guard l(bm); if (!onair) { onair = true; flow.start(nowms(), target.goggles, target.bind_until); } bindlook(nowms()); w = flow.want(); } if (bind == kFailed || bind == kPartial) break;   // sending ends with the binding
        Bytes p; { std::lock_guard l(qm); if (f0 < 0) f0 = sl - (sq.empty() ? int64_t(nowat) : sq.front().n); nowat = sl - f0; while (!sq.empty() && (sq.front().n < nowat || !(sq.front().w == w))) sq.pop_front(); if (sq.empty() || sq.front().n > nowat) continue; p = std::move(sq.front().p); sq.pop_front(); }
        const bool g = dev->send_packet(p.data(), p.size()); sent++; bad = g ? 0 : bad + 1; if (bad > 20) { log("20 sends failed in a row"); break; } continue; }
      // 340 slots = 2.4 s: the VTX lets go of its goggles 2000 ms after the last beacon it accepted [C]; before that it does not take a new start.
      if (f0 < 0) { f0 = run > 1 ? sl + 340 : sl; first = f0; cs = -1; }
      if (sl < f0) continue;                                                                   // silent, so that the VTX lets go (2 s without a beacon) before it is called again
      // 840 slots = 6 s: a new link needs up to 1.6 s [M], one that broke gets time to come back.
      if (sl - f0 > 840 && nowms() - lastok > 3000) { f0 = sl + 340; first = f0; cs = -1; quick = true; relinks++; log("no blocks for 3 s, linking again"); continue; }
      // Sometimes the VTX keeps answering (BPSK) and never goes to video; it lets go 2 s after our last searching beacon. Normally video comes 1.2 to 1.6 s after the start.
      // 250 slots = 1.8 s, 420 = 3 s. 100 slots = .7 s of silence is enough here, since the VTX's 2 s are already running. [M] four of four such links
      // came to
      // video this way. 1200 ms, 30 and the factor 4 [G].
      if (sl - f0 <= 250) nbpsk = nvid = 0; else if (sl - f0 > 420 && sl - f0 < 840 && quick && nowms() - lastok > 1200 && nbpsk >= 30 && nvid * 4 < nbpsk) { f0 = sl + 100; first = f0; cs = -1; relinks++; nbpsk = nvid = 0; log("the VTX answers but sends no video, linking again"); continue; }
      const int64_t i = sl - f0; if (i >= kDivFrom && (i - kDivFrom) % div()) continue;
      // Commands start at the beginning of a round of 32, not before two rounds of the running link. 12 tries [G].
      std::shared_ptr<Cmd> cc; bool gaveup = false; { std::lock_guard l(cm); cc = cmd; if (cc && i >= kLoop + 64 && (i - kLoop) % 32 == 0 && cs < 0) { if (cc->tries >= (cc->quiet ? 2 : 12)) { gaveup = !cc->quiet; cmd.reset(); cc.reset(); } else { cc->tries++; cs = i; } } }
      if (gaveup) { std::lock_guard l(sm); cmdstate = "failed"; }
      const size_t ck = cs >= 0 ? size_t(i - cs) / size_t(div()) : 0; const bool isc = cs >= 0 && cc && (i - cs) % div() == 0 && ck < cc->pk.size(); if (cs >= 0 && !isc) cs = -1;
      // Order of the packs in PQ: 0 step 5, 32 step 3, 64 step 2.
      const Bytes c = isc ? wrap(cc->pk[ck]) : Bytes{}; const int ev = ask_every, lo = ask_low; const size_t at = size_t((i - kLoop) & 31); int up = i >= kLoop + 32 ? ask_base == 3 ? 32 : ask_base == 2 ? 64 : -1 : -1; if (!isc && i >= kLoop && ev > 0) { const int k = int(asked++ % unsigned(ev)); if (k == 0) up = ask_base == 3 ? -1 : 0; else if (k == 1 && lo) up = lo == 3 ? 32 : 64; }   /* above 3 comes 4 = PK, above 4 comes 5 */   /* up, then down: always in this order, so that the VTX never counts to a real change */
      const Bytes &p = isc ? c : up >= 0 ? PQ[size_t(up) + at] : PK[size_t(i < kBeacons ? i : kLoop + (i - kLoop) % 32)]; const bool g = dev->send_packet(p.data(), p.size()); sent++; bad = g ? 0 : bad + 1; if (bad > 20) { log("20 sends failed in a row"); break; } }
      txend = true; });
    // 500, 40, 6, 12000 and 30000 below [G].
    struct Watch { int64_t at = 0, notbefore = 0; uint64_t n1 = 0, n2 = 0; int both = 0, single = 0, rl = 0; int64_t settle = 0; } wt; int turn = -1;   // turn: change to shared (1) or own slots (0)
#ifdef AVRX_TWO
    struct Rx2End { Impl &e; ~Rx2End() { decltype(e.rx2) x; { std::lock_guard l(e.sm); x = std::move(e.rx2); } } } rx2end{*this};
    // 500 ms: the first adapter had video just now, so the second one may judge its place.
    if (target.second) { auto x = std::make_unique<SecondRx<Tracker, Sched>>(*T, plan2, intervals(plan2), [this](const std::string &t) { log(t); }, [this](const ShotResult &r) { second(r); }, [this] { return nvid > 0 && nowms() - lastok < 500; }, [this](int seq) { if (!sharing) return true; std::lock_guard l(m); return !(shares.had[size_t(seq & 255)] & 1); });   /* sharing the slots: only blocks count that the first one does not have (yet) */ libusb_device *d = libusb_get_device(s.handle()); x->start(oo.channel, plan->wifi_centre_mhz, int(std::lround(plan->video_off_hz / 1e6)), libusb_get_bus_number(d), SecondRx<Tracker, Sched>::ports(d)); std::lock_guard l(sm); rx2 = std::move(x); }
#endif
    priority(-16); while (!halt && !txend) {
      // 30 s before sharing is tried again after it failed; 12 s until the second adapter must have found its frame.
      if (turn >= 0) { share(turn == 1); log(turn ? "two adapters share the slots, for more video" : "each adapter catches every block again"); bool lost; { std::lock_guard l(cm); lost = bool(cmd) && !cmd->quiet; cmd.reset(); } if (lost) { std::lock_guard l(sm); cmdstate = "failed"; } const int64_t t = nowms(); wt = {t, t + (!turn && more ? 30000 : 0)}; wt.rl = relinks; wt.settle = t + 12000; turn = -1;
#ifdef AVRX_TWO
        if (rx2) rx2->replan(plan2, intervals(plan2));
#endif
      }
      { std::lock_guard l(m); tx0 = -1; tr.sd = plan1; tr.restart(); } FrameLock FL(s, gain, intervals(plan1)); FL.tx_period5 = 35815; uint32_t arm0 = 0; int64_t wide5 = 0; bool a0 = false; int high = 0; { std::lock_guard l(tm); chip5 = -1; starts++; } const auto rs = clk::now();
      // 20000: the first slot begins 4 ms after the first capture (framelock_tx.h). 5000 = 1 ms, three in a row: see below.
      err = FL.run([&](Shot &&x) { if (!a0) { a0 = true; arm0 = x.arm5; tx0 = 20000; } { std::lock_guard l(tm); if (chip5 >= 0) stall = std::max(int(stall), int(std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - chipt).count())); wide5 += int32_t(x.arm5 - arm0); arm0 = x.arm5; const bool fresh = chip5 < 0; chip5 = wide5 - 20000 + int64_t(x.end_us * 5); const int64_t a = chip5 - ours(); high = !fresh && a > ahead + 5000 ? high + 1 : 0; if (!high || high > 3) ahead = fresh ? a : std::max(ahead - 10, a); else ahead -= 10; chipt = clk::now(); }
#ifdef AVRX_DUMP   /* tests on the PC: keeps captures taken while a lower rate step is asked for, 600 for each */
      // 600: 3 s [G].
      { static FILE *df = std::fopen(std::getenv("DUMP") ? std::getenv("DUMP") : "/dev/null", "wb"); static int dn[5] = {}; const int st = ask_base; if (st < 4 && df && dn[st]++ < 600) std::fwrite(x.w.data(), 8, x.w.size(), df); }
#endif
      /* - 10: the clocks may drift apart by 370 ppm; a jump of more than 1 ms ahead counts only after three in a row */ push(std::move(x)); if (const int w = std::clamp(int(want_power), 0, int(max_power)); w != now_power) { dev->SetTxPower(uint8_t(w)); now_power = w; log("sending power " + std::to_string(w) + ", the adapter reports " + std::to_string(dev->GetTxPowerState().ofdm_index)); }
#ifdef AVRX_TWO
      // Twice a second: do both adapters deliver? Sharing needs 3 s of that; when one stops for 3 s, or less video is wanted, it ends.
      if (const int64_t t = nowms(); rx2 && t - wt.at >= 500) { const uint64_t a = nrec, b = rx2->blocks; const bool ga = a > wt.n1 + 40, gb = rx2->state == 2 && b > wt.n2 + 40; wt.at = t; wt.n1 = a; wt.n2 = b; wt.both = ga && gb ? wt.both + 1 : 0; if (wt.rl != relinks) { wt.rl = relinks; wt.settle = t + 12000; } wt.single = ga != gb && t > wt.settle ? wt.single + 1 : 0;   /* after a new call the second one needs some seconds to find its frame */
        const bool want = more && automore; bool idle; { std::lock_guard l(cm); idle = !cmd; }
        if (!sharing && want && wt.both >= 6 && t > wt.notbefore && idle) turn = 1; else if (sharing && (wt.single >= 6 || (!want && idle))) turn = 0; if (turn >= 0) { std::lock_guard l(tm); chip5 = -1; return false; } }   /* chip5: the sender waits until the chip runs again */
#endif
      return !halt && !txend; }, [&] { return tr.out.exchange(0); }, [&] { return newgain.exchange(0); });
      // Six faults in a row, but a run of a minute forgets the old ones [G].
      if (!err.empty()) { log("stream fault: " + err); if (clk::now() - rs > std::chrono::seconds(60)) faults = 0; if (++faults > 5) break; }
    }
    txend = true; tx.join(); if (feed.joinable()) feed.join(); if (!ferr.empty()) err = ferr; if (!halt && err.empty() && bind != kFailed && bind != kPartial) err = "the adapter stopped sending";
  } catch (const std::exception &e) { err = e.what(); }
  finish(); if (!halt && !err.empty()) set("error", err);
}
#endif

Engine::Engine(EngineConfig c, EngineOut o) : p(std::make_unique<Impl>(std::move(c), std::move(o))) {}
Engine::~Engine() { stop(); }
void Engine::stop() { p->halt = true; if (p->main.joinable()) p->main.join(); p->halt = false; }
bool Engine::Impl::aim(const RadioTarget &t) {
  const ChanPlan *c = find_channel(t.channel_mhz); { std::lock_guard l(sm); error.clear(); problem.clear(); bind = kOff; found = 0; if (c) { target = t; plan = c; } }
  if (c && (t.goggles == 0 || t.goggles == 0xffffffffu)) { set("error", "this goggles ID cannot be used"); return false; }
  // Also 0: it is what a damaged beacon would give.
  if (c && !t.bind && !t.listen && (t.vtx == 0 || t.vtx == 0xffffffffu)) { set("error", "no VTX chosen"); return false; }   // ffffffff would call every VTX
  if (!bad.empty() || !c) { set("error", bad.empty() ? "channel " + std::to_string(t.channel_mhz) + " MHz is not available" : bad); return false; } return true;
}
bool Engine::start_radio(int fd, RadioTarget t) {
  stop(); if (!p->aim(t)) return false;
#ifdef AV_RADIO
  p->running = true; p->main = std::thread([this, fd] { p->radio(fd); p->running = false; std::lock_guard l(p->sm); if (p->state != "error") p->state = "stopped"; }); return true;
#else
  (void)fd; return false;
#endif
}
bool Engine::start_replay(const std::string &path, bool loop, RadioTarget t) { stop(); if (!p->aim(t)) return false; p->running = true; p->main = std::thread([this, path, loop] { p->replay(path, loop); p->running = false; std::lock_guard l(p->sm); if (p->state != "error") p->state = "stopped"; }); return true; }
// 127: the register has 7 bits; the true limit, the adapter's calibrated level, is applied in radio().
void Engine::power(int index) { p->want_power = std::clamp(index, 0, 127); }
void Engine::quality(bool more) { p->automore = true; p->quality(more); }   /* 6:2 on step 3: 3.6 Mbit/s, 60 pictures/s, 0.2 % lost. Step 4 with 3:3 gave 7-8, but the VTX dropped out twice in about five minutes */
void Engine::ask(int every, int low, int base) { p->automore = false; p->ask_base = base == 3 || base == 2 ? base : 4; p->ask_low = low == 3 || low == 2 ? low : 0; p->ask_every = every > 1 ? every : 0; p->more = every > 1; }
std::vector<uint16_t> Engine::osd(int known) { return p->osd.screen(known); }
bool Engine::command(const std::string &name) {
  { std::lock_guard l(p->sm); if (p->state != "linking" || (p->bind != Impl::kOff && p->bind != Impl::kFound)) return false; }                // a replay has nobody to answer
  // 60000: the number has 16 bits; it must never be 0 [G].
  auto k = std::make_shared<Impl::Cmd>(); if (!Impl::request(name, p->cseq++ % 60000 + 1, *k)) return false;
  { std::lock_guard l(p->cm); if (!p->linkset || (p->cmd && !p->cmd->quiet)) return false; }
  // 0x20 and mid (28 camera, 13 system): sender and receiver inside the VTX [C].
  Bytes u{uint8_t(0x20), uint8_t(k->mid)}; for (size_t i = 0; i + 1 < k->req.size(); i += 2) u.push_back(uint8_t(std::stoi(k->req.substr(i, 2), nullptr, 16)));   /* req is hex text */ if (!p->pack(*k, u)) return false;
  { std::lock_guard l(p->cm); if (!p->linkset || (p->cmd && !p->cmd->quiet)) return false; p->cmd = k; }
  std::lock_guard l(p->sm); p->cmdname = name; p->cmdstate = "sending"; return true; }
std::string Engine::status() {
  // 900 ms: rates over about a second, however often the caller asks.
  Impl &e = *p; Shares h; { std::lock_guard lm(e.m); h = e.shares; }   /* never m inside sm: the decoders take them the other way round */ std::lock_guard l(e.sm); const int64_t t = nowms(); if (e.lt == 0 || t - e.lt > 900) { const float d = e.lt ? float(t - e.lt) / 1000 : 0; if (d > 0) { e.mbit = float(e.nbytes - e.lb) * 8e-6f / d; e.recs = float(e.nrec - e.lr) / d; e.fps = float(e.npics - e.lp) / d; e.caps = float(e.nshot - e.ls) / d; } e.lt = t; e.lb = e.nbytes; e.lr = e.nrec; e.lp = e.npics; e.ls = e.nshot; }
  auto esc = [](const std::string &s) { std::string r; for (char c : s) if (c == '"' || c == '\\') { r += '\\'; r += c; } else r += uint8_t(c) < 32 ? ' ' : c; return r; };
  std::string tl; { std::istringstream ss(e.tel); std::string k, v; while (ss >> k >> v) tl += (tl.empty() ? "" : ",") + ("\"" + k + "\":" + (k == "agc" ? "[" + v + "]" : v)); }
  char b[700]; std::snprintf(b, sizeof b, "\"link\":%s,\"locked\":%s,\"mbit\":%.2f,\"blocks\":%.0f,\"captures\":%.0f,\"fps\":%.1f,\"pictures\":%llu,\"lost\":%llu,\"got\":%llu,\"dropped\":%llu,\"sent\":%d,\"missed\":%d,\"stall_us\":%d,\"relinks\":%d,\"gain\":%d,\"level\":%.0f,\"evm\":%.1f,\"cost_us\":%d,\"threads\":%d,\"tel_age\":%lld",
    t - e.lastok < 1000 ? "true" : "false", e.locked > 20 ? "true" : "false", e.mbit, e.recs, e.caps, e.fps, (unsigned long long)e.npics, (unsigned long long)e.nlost, (unsigned long long)e.ngot, (unsigned long long)e.ndrop, int(e.sent), int(e.missed), int(e.stall.exchange(0)), int(e.relinks), int(e.gain), float(e.level), float(e.evm), int(e.cost_us), e.cfg.threads, (long long)(e.telat ? t - e.telat : -1));
  static const char *const kBind[] = {"off", "waiting", "found", "failed", "partial"}; std::string bs; if (e.target.bind) { std::lock_guard lb(e.bm); bs = std::string(",\"bind_step\":\"") + e.flow.letter() + "\",\"bind_note\":\"" + e.flow.note + "\",\"candidate\":\"" + (e.flow.id ? hex8(e.flow.id) : "") + "\""; } char b2[400]; std::snprintf(b2, sizeof b2, "\"osd_frames\":%d,\"osd_bad\":%d,\"power\":%d,\"power_max\":%d,\"more\":%s,\"pics_dropped\":%llu,\"width\":%d,\"height\":%d,\"shift\":%d,\"layout\":%d,\"prefix\":%.2f,\"kurt\":%.2f", e.osd.frames(), e.osd.bad(), int(e.now_power), int(e.max_power), e.more ? "true" : "false", (unsigned long long)e.odrop, int(e.width), int(e.height), int(e.shift), int(e.layout), float(e.prefix), float(e.kurt));
  std::string two;
#ifdef AVRX_TWO
  if (e.rx2) { char b3[400]; static const char *const st[] = {"off", "starting", "listening", "ended"}; std::snprintf(b3, sizeof b3, ",\"sharing\":%s,\"rx2\":\"%s\",\"rx2_state\":\"%s\",\"rx2_blocks\":%llu,\"rx2_level\":%.0f,\"rx2_gain\":%d,\"rx2_evm\":%.1f,\"rx2_dropped\":%d,\"had_both\":%llu,\"had_first\":%llu,\"had_second\":%llu,\"had_none\":%llu", e.sharing ? "true" : "false", e.rx2->state == 2 ? e.rx2->chip.c_str() : "", st[e.rx2->state], (unsigned long long)e.rx2->blocks, float(e.rx2->level), int(e.rx2->gain), float(e.rx2->evm), int(e.rx2->dropped), (unsigned long long)h.both, (unsigned long long)h.one, (unsigned long long)h.two, (unsigned long long)h.none); two = b3; }
#endif
  return "{\"state\":\"" + e.state + "\",\"error\":\"" + esc(e.error) + "\",\"chip\":\"" + esc(e.chip) + "\",\"cmd\":\"" + e.cmdname + "\",\"cmd_state\":\"" + e.cmdstate + "\"," + b + ",\"channel\":" + std::to_string(e.target.channel_mhz) + ",\"vtx\":\"" + hex8(e.found ? uint32_t(e.found) : e.target.bind ? 0xffffffffu : e.target.vtx) + "\",\"bind\":\"" + kBind[e.bind] + "\"" + bs + (e.found ? ",\"found\":\"" + hex8(e.found) + "\"" : "") + (e.seen ? ",\"on_screen\":\"" + hex8(e.seen) + "\"" : "") + (e.heardg ? ",\"heard_goggles\":\"" + hex8(e.heardg) + "\"" : "") + (e.heardv ? ",\"heard_vtx\":\"" + hex8(e.heardv) + "\"" : "") + ",\"problem\":\"" + (e.state == "stopped" ? "" : e.problem) + "\"," + b2 + two + ",\"tel\":{" + tl + "}}";
}
} // namespace avrx
