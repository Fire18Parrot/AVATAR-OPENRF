// SPDX-License-Identifier: GPL-2.0-only
// By timaa66. Labels: [M] measured with their one adapter, phone and VTX (docs/RTL8812BU.md; the numbers in brackets are the paragraphs there), [C] read
// from code, [G] a guess. What has no label was chosen by the author; no comparison is written down, so treat it as [G].
// See txlab.h. Slots, steering of the sender and the beacon order follow AVATAR-OPENRF's engine.cpp.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <vector>
#define private public // the packet builder and the register access of devourer's device (as AVATAR-OPENRF reaches them)
#include "jaguar2/RtlJaguar2Device.h"
#undef private
#include "jaguar2/FrameParserJaguar2.h"
#include "jaguar2/HalmacJaguar2Fw.h"
#include "RadiotapBuilder.h"
#include "TxMode.h"
#include "receiver.h"
#include "stream88xx.h"
#include "cpu88xx.h"
#include "c2h88xx.h"
#include "recorder.h"
#ifndef __EMSCRIPTEN__
#include <sys/resource.h>
#include <libusb.h>
#endif
#include "txlab.h"
#include "txlab/beacongen.h"
#include "txlab/vdec.h"
#include "txlab/live.h"
#include "txlab/telemetry.h"
#include "txlab/reply.h"
#include "txlab/beat.h"
#include "txlab/tables_bin.h"

#ifdef __ANDROID__
// [G] both: receiving stops first when the picture or the USB thread gets no processor.
static constexpr int kSpare = 2; /* processor threads left to the rest */
#else
static constexpr int kSpare = 3;
#endif
using namespace wsdr;
using clk = std::chrono::steady_clock;
using cf = std::complex<float>;
namespace {
// 35815 = the VTX's frame, 7163.0 us [M]. 20000 = 4 ms: about half a frame, so that sending never falls into the first capture. 2048 = one bank of 8192
// samples at 20 MS/s.
constexpr int64_t kP5 = 35815, kFirst5 = 20000, kBank5 = 2048, kGuardUs = 20; // fifths of a us
constexpr size_t kBankN = 8192, kRing = 96, kWin = 32768, kBins = 72;
constexpr double kSlotN = kP5 * 4.0; constexpr int64_t kNone = INT64_MIN;                  // samples at 20 MS/s
int64_t host5() { return std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now().time_since_epoch()).count() / 200; }
enum Phase { Listen, Base, Scan, Quiet, Confirm, Link, Live, Over };
constexpr int kLiveN = 32256, kDiv = 3; /* or 2: less waiting, one copy to spare instead of two */ // samples of one block with 190 us to spare on both sides; a beacon every third slot once linked, as AVATAR-OPENRF does: the VTX repeats its blocks in between
const char *phase_name(Phase p) { static const char *n[] = {"listen", "seed71", "scan", "quiet", "confirm", "link", "live", "over"}; return n[p]; }
}

// Late packets are lost calls, so sending and capturing go before everything else. Where the system refuses this, no harm is done.
static void urgent(int nice) {
#ifndef __EMSCRIPTEN__
  setpriority(PRIO_PROCESS, 0, nice); // this thread only, on Linux and Android
#else
  (void)nice;
#endif
}
#ifndef __EMSCRIPTEN__
// Packets to the chip without waiting for them. Whoever handles libusb's events ends them: the capture, and a thread of ours for the time around it.
class SendPipe {
  struct Slot { libusb_transfer *x = nullptr; std::vector<uint8_t> d; std::atomic<bool> busy{false}; std::atomic<uint64_t> *bad = nullptr; };
  std::array<Slot, 16> s; libusb_device_handle *h; libusb_context *ctx; std::atomic<bool> end{false}; std::thread ev;
  static void LIBUSB_CALL done(libusb_transfer *x) { auto *q = static_cast<Slot *>(x->user_data); if (x->status != LIBUSB_TRANSFER_COMPLETED) ++*q->bad; q->busy = false; }
public:
  std::atomic<uint64_t> bad{0}, full{0};
  SendPipe(libusb_device_handle *a, libusb_context *c) : h(a), ctx(c) { for (auto &q : s) { q.x = libusb_alloc_transfer(0); q.bad = &bad; } ev = std::thread([this] { urgent(-16); while (!end) { timeval tv{0, 20000}; libusb_handle_events_timeout_completed(ctx, &tv, nullptr); } }); }
  bool send(int ep, const uint8_t *p, size_t n) { for (auto &q : s) if (!q.busy) { q.d.assign(p, p + n); q.busy = true; libusb_fill_bulk_transfer(q.x, h, uint8_t(ep), q.d.data(), int(n), done, &q, 500); if (libusb_submit_transfer(q.x) == 0) return true; q.busy = false; bad++; return false; } full++; return false; }
  ~SendPipe() { for (auto &q : s) if (q.busy) libusb_cancel_transfer(q.x); bool left = true; for (int i = 0; i < 100 && left; i++) { left = false; for (auto &q : s) left |= q.busy; if (left) std::this_thread::sleep_for(std::chrono::milliseconds(10)); } end = true; ev.join(); if (!left) for (auto &q : s) libusb_free_transfer(q.x); }
};
#endif
struct TxLab::Impl {
  TxLabOpts o; Out out; Logger_t lg = std::make_shared<Logger>();
  std::atomic<bool> stop{false}, done{false}; std::string why;
  std::thread main, tx; std::vector<std::thread> dec;
  std::mutex jm; void js(const std::string &s) { std::lock_guard l(jm); out.json(s); }
  void note(const std::string &s) { std::string e = s; for (char &c : e) if (c == '"' || c == '\\' || (unsigned char)c < 32) c = ' '; js("{\"ev\":\"lab\",\"note\":\"" + e + "\"}"); }

  // a restart of the capture goes on in step with the slots before it (StreamCfg::tx_grid5)
  int64_t first5 = kFirst5; double kFirstN = kFirst5 * 4.0; uint32_t grid5 = 0; int64_t gridslot = 0; std::atomic<int64_t> moved{kNone}, resumed{0}; std::atomic<uint64_t> gapn{0}, bankn{0}; // first5, kFirstN: this run's first slot after the arm; moved: the old number of the new slot 0
  // the stream's clock, from the banks: position in fifths of a us since the capture began
  std::mutex cm; std::condition_variable cc; uint64_t ticks = 0; int64_t pos5 = -1, ahead = 0; int high = 0; std::atomic<int> runs{0};
  // sender's state, read by the others
  std::atomic<int> phase{Listen}, seed{71}, variant{0}; std::atomic<int64_t> slot{0}, link0{-1}; std::atomic<uint64_t> sent{0}, missed{0};
  // what the decoders found
  // 71: the value the adapter's scrambler starts with [M, also on the RTL8812EU].
  struct Heard { int run; int64_t slot; uint32_t vtx, gog; int state; }; std::mutex hm; std::vector<Heard> heard;
  std::atomic<uint64_t> looked{0}, busy{0}, synced{0}, replies{0}, blocks{0}, vsync{0}, vbad{0}; std::map<int, int> bits; float evm = 0; std::atomic<int> want_igi{0};
  std::atomic<float> noise{0}, level{0};
  struct Job { int run; int64_t slot; bool video; std::vector<uint64_t> w; bool live = false; int blk = 0; double off = 0; int64_t set = 0; int turn = 0; int h0 = 0, h1 = 0; /* samples h0 up to h1 are missing */ }; std::mutex qm; std::condition_variable qc; std::deque<Job> q;
  // power over the beacon period: before and while sending
  std::array<double, kBins * 2> prof[2]{}; std::array<uint32_t, kBins> profn[2]{};
  rec::Recorder rec; std::atomic<int> recwant{0}; std::atomic<bool> filed[4]{}; void want(int k) { if (!recwant && !filed[k].exchange(true)) recwant = k; } /* one of each: 1 sending, 2 link, 3 answer */ std::string rectag; int64_t recphase = 0;

  // [M, 4] with 29 to 41 the send queue filled up within .2 s, never seen at 48 or more; 0x3e = 62.
  int igi0 = 0x3e;
  Impl(const TxLabOpts &x, Out u) : o(x), out(std::move(u)) { lg->set_level(Logger::Level::Warn); want_igi = igi0 = Receiver::igi_for(o.gain_db, false); main = std::thread([this] { urgent(-16); run(); }); }
  ~Impl() { stop = true; qc.notify_all(); if (main.joinable()) main.join(); }

  // ---- live ----
  // 4 steps = 44 kHz and 229 us: where the VTX and this adapter usually are [M]; both are corrected from the first block read.
  std::mutex vm; avrx::LiveVideo lv; std::atomic<int> askstep{2}, shift{4}, nfail{0}; std::atomic<bool> wide{false}; std::atomic<double> toff{229}; std::atomic<int64_t> newest{kNone}, freshslot{kNone}; /* slots: the last one read, the last one with new blocks */ std::atomic<bool> again_{false}; int64_t deafsince = 0; int deafs = 0; bool kicked = false; /* the VTX hears us while new blocks come; deaf...: sender's */ std::atomic<int64_t> f0{kNone}, lastok{0}, relinks{0}; // f0: the slot of this link's first beacon
  std::atomic<uint64_t> tried{0}, good{0}, skipped{0}, dropped{0}, fresh{0}, holed{0}, mended{0}; std::atomic<int> cost{0}, bestturn{0}; std::atomic<int> waiting{0}, searching{0}; struct Mean { std::atomic<int64_t> sum{0}; std::atomic<int> n{0}, most{0}; void add(int v) { sum += v; n++; if (v > most) most = v; } std::string take() { const int k = n.exchange(0); const int64_t t = sum.exchange(0); return std::to_string(k) + " of " + std::to_string(k ? t / k : 0) + " us, most " + std::to_string(most.exchange(0)); } } okus, badus, allus; /* time for blocks read, not read, and searched with every carrier */ std::atomic<int> stale{0}; /* blocks read since the last new one: many when the VTX repeats itself, none in a fade */ int maxq = 60; /* pieces in line, and the most there may be */ bool plenty = false; /* enough processor time to read every copy */ std::map<int, int> every; uint32_t gapat = 0; /* banks between two gaps: the stream's thread */ std::string tel, lastmsg, seenid; std::vector<float> rm; int gwait = 0; std::array<uint64_t, 3> freshturn{}; std::map<int64_t, int> setn; // under vm
  std::mutex cmdm; std::deque<std::vector<uint8_t>> cmds; // pieces of 10 bytes for the next beacons
  static int64_t nowms() { return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count(); }
  void answer(const std::vector<uint8_t> &body) { // a message to the VTX: outer frame, 10 bytes a beacon, twice
    // Layout as in engine.cpp, pack(). Twice: there is no answer to wait for here.
    std::vector<uint8_t> u{0xff, 0x5a, 0x0f, uint8_t(body.size()), uint8_t(body.size() >> 8)}; unsigned h = 0, s = 0; for (uint8_t x : u) h += x; u.push_back(uint8_t(h)); for (uint8_t x : body) s += x; u.insert(u.end(), body.begin(), body.end()); u.push_back(uint8_t(s)); u.push_back(uint8_t(s >> 8));
    std::lock_guard l(cmdm); if (cmds.size() > 20) return; for (int t = 0; t < 2; t++) { for (size_t i = 0; i < u.size(); i += 10) { const size_t m = std::min<size_t>(10, u.size() - i); std::vector<uint8_t> e{uint8_t(m << 2)}; e.insert(e.end(), u.begin() + long(i), u.begin() + long(i + m)); cmds.push_back(std::move(e)); } for (int q = 0; q < 4; q++) cmds.push_back({}); }
  }
  void heardfrom(const std::vector<uint8_t> &p) { // a message of the VTX, under vm
    const std::string h = avrx::hexs(p); if (h == lastmsg) return; lastmsg = h; if (const std::string t = avrx::status_line(p); !t.empty()) tel = t;
    // 29 bytes, type 1: the VTX's record with both IDs, see engine.cpp, whose().
    if (p.size() == 29 && p[0] == 1 && !o.send) { if (!idsread.exchange(true)) js("{\"ev\":\"ids\",\"goggles\":\"" + h.substr(6, 8) + "\",\"vtx\":\"" + h.substr(14, 8) + "\"}"); return; }
    if (p.size() == 29 && p[0] == 1) { const std::string id = h.substr(14, 8) + " (its goggles " + h.substr(6, 8) + ")"; if (id != seenid) { seenid = id; char want[9]; std::snprintf(want, 9, "%08x", uint32_t(vtxid)); note(std::string("the video names its VTX: ") + (h.substr(14, 8) == want ? "yours" : "ANOTHER ONE")); if (h.substr(14, 8) != want && o.live) foreign = true; } }
    if (p[0] == 4 && p.size() >= 40 && p.size() <= 80) { auto u32 = [&](size_t i) { return uint32_t(p[i]) | uint32_t(p[i + 1]) << 8 | uint32_t(p[i + 2]) << 16 | uint32_t(p[i + 3]) << 24; }; const uint32_t w = u32(9), hh = u32(13), n = u32(p.size() - 4); if (w >= 16 && w <= 8192 && hh >= 16 && hh <= 8192) { note("the VTX announces " + std::to_string(w) + "x" + std::to_string(hh) + " at " + std::to_string(u32(17)) + " pictures a second, confirming"); answer({8, uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16), uint8_t(n >> 24)}); } }
  }
  // Some blocks of weak signal, as captured, to work on the decoder later: "T4UW", then for each a head of 8 int32 (slot, block, shift, gain, error in .1 dB, flags: 1 read 2 known 4 searched, ms, samples) and 6 bytes a sample.
  std::mutex wm; std::vector<std::vector<uint8_t>> weak; int64_t weakat = 0; int weakn[3] = {0, 0, 0}; std::vector<int> weakkind;
  void keepweak(const Job &j, const avrx::ShotResult &r, bool known, bool full) {
    if (!o.keep_weak || !good || j.h1 > j.h0) return; bool ok = false; float e = 0; for (auto &b : r.blocks) if (b.ok) { ok = true; e = b.evm; } const int k = ok ? 0 : known ? 1 : 2; if (ok && e < -10) return; const int64_t t = nowms();
    std::lock_guard l(wm); if (t - weakat < 60) return; if (weakn[k] >= (k == 1 ? 40 : 12)) { for (size_t i = 0; i < weak.size(); i++) if (weakkind[i] == k) { weak.erase(weak.begin() + long(i)); weakkind.erase(weakkind.begin() + long(i)); break; } } else weakn[k]++; /* the latest ones are kept */ weakkind.push_back(k); weakat = t; const int32_t h[8] = {int32_t(j.slot), j.blk, int(shift), int(want_igi), int(e * 10), int(ok) | known << 1 | full << 2, int32_t(t % 100000000), int32_t(j.w.size())};
    std::vector<uint8_t> v(32 + j.w.size() * 6); std::memcpy(v.data(), h, 32); uint8_t *p = &v[32]; for (const uint64_t x : j.w) { const uint64_t y = (x & 0xffffff) | (x >> 32 & 0xffffff) << 24; std::memcpy(p, &y, 6); p += 6; } weak.push_back(std::move(v));
  }
  // No new video for a while, and yet blocks that cannot be read: is it the VTX's answer to a call? Then it has let go of us and waits. (Its third block is the one that reads.)
  std::atomic<int64_t> lastnew{0}, waits{0}; std::atomic<bool> asking{false}; std::atomic<int> replying{0};
  void answerjob(avrx::ReplyDecoder &rd, const Job &j) {
    if (!o.send || !good || j.blk != 2 || j.h1 > j.h0 || nowms() - lastnew < 150 || asking.exchange(true)) return;
    std::vector<cf> a(j.w.size()), b(j.w.size()); for (size_t i = 0; i < j.w.size(); i++) { const uint64_t w = j.w[i]; a[i] = {float(rec::s12(w)), float(rec::s12(w >> 12))}; b[i] = {float(rec::s12(w >> 44)), float(rec::s12(w >> 32))}; }
    const auto r = rd.decode(a.data(), b.data(), a.size(), (o.channel_mhz - o.centre_mhz) * 1e6); asking = false;
    if (r && r->goggles == o.goggles && r->vtx == uint32_t(vtxid)) { replies++; { std::lock_guard l(hm); heard.push_back({j.run, j.slot, r->vtx, r->goggles, rd.info.state}); } waits = nowms(); }
  }
  // The data rate, by the blocks read (under vm): down at once when the signal nears the limit of 16QAM, up again after a while of good signal, later and later when that did not last.
  std::atomic<int64_t> lastread{0}; // a block was really read (lastok also starts anew with each call)
  // Our calls leave from the antenna that hears the VTX better: the way is the same in both directions. Under vm.
  std::atomic<int> txant{0}; double antdb = 0; int64_t txat = 0; int txn = 0;
  void sendfrom(int a, const char *why) { txant = a; txat = nowms(); if (++txn <= 60) { char b[160]; std::snprintf(b, sizeof b, "calls now from antenna %d: %s, antenna 2 is %+.0f dB; the VTX said: %s", a + 1, why, antdb, tel.substr(0, 60).c_str()); note(b); } }
  void antennas(float a, float b) { if (!o.tx_antenna || txant < 0 || a <= 0 || b <= 0) return; antdb = antdb * .95 + 20 * std::log10(b / a) * .05; if (nowms() - txat < 400) return; if (txant == 0 ? antdb > 3 : antdb < -3) sendfrom(1 - txant, "it hears the VTX better"); }
  std::atomic<int> askmost{2}; double sigq = 0, sigbad = 0; int64_t upat = 0, goodfrom = 0, upwait = 1000; int turnsn = 0;
  void autorate(bool ok, float e) {
    if (!o.autorate) return; sigbad = sigbad * .93 + (ok ? 0 : .07); if (ok) sigq = sigq == 0 ? e : sigq * .9 + e * .1; if (askmost < 3) { goodfrom = 0; return; } const int64_t t = nowms();
    auto say = [&](const char *w) { if (++turnsn > 60) return; char b[120]; std::snprintf(b, sizeof b, "data rate %s: error %.1f dB, %.0f %% not read", w, sigq, sigbad * 100); note(b); };
    // [M, 8] down at -13.5 dB, up again above -18 dB. The gap between the two and the growing waits keep the rate from going to and fro.
    if (askstep >= 3) { if (sigq > -13.5 || sigbad > .24) { askstep = 2; goodfrom = 0; upwait = t - upat < 8000 ? std::min<int64_t>(upwait * 2, 16000) : 2500; say("down"); } }
    else if (sigq < -18 && sigbad < .03) { if (!goodfrom) goodfrom = t; else if (t - goodfrom > upwait) { askstep = 3; upat = t; goodfrom = 0; say("up"); } } else goodfrom = 0;
  }
  // Live blocks waiting or in work, by their time on the air (under qm). What is older than all of them has been decoded or is lost.
  std::multiset<int64_t> pending; int64_t lastpos = -1;
  void settle(int64_t pos) { int64_t d; { std::lock_guard l(qm); if (auto k = pending.find(pos); k != pending.end()) pending.erase(k); d = (pending.empty() ? lastpos + 1 : *pending.begin()) - 8; /* two slots more: a block that was missed comes again when the VTX has not heard the next call */ } std::lock_guard l(vm); lv.drain(d); }
  bool livejob(VDec &vd, const Job &j) { // true: something was sent there, but no video
    { std::lock_guard l(vm); auto it = setn.find(j.set); if (!plenty && it != setn.end() && it->second >= 4 && fresh > 200 && freshturn[size_t(j.turn)] * 20 < fresh) { skipped++; return false; } } // all four of this set are in
    const auto t0 = clk::now(); const bool known = o.send && linkedonce && nowms() - lastok < 3000; /* the carrier was right a moment ago: this is a fade, so go on reading every block and search with one in 32 only */ const bool want = known ? nfail > 60 && j.slot % 8 == 0 && j.blk == 0 : wide || nfail > 60; bool full = false; if (want) { if (!known) wide = true; const int most = good ? 1 : 3; if (searching.fetch_add(1) < most) full = true; else searching--; if (!full && !good && j.slot % 4 != j.blk) { dropped++; return false; } } // looking for the carrier is slow: one decoder at a time does it, the others go on at the last one
    vd.mix20 = o.channel_mhz - o.centre_mhz; vd.set_hole(j.h0, j.h1); vd.set_fast(true, waiting > maxq / 2); const auto r = vd.shot(j.w.data(), kLiveN, full ? 999 : int(shift)); if (full) searching--; const int us = int(std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - t0).count()); (r.blocks.size() && std::any_of(r.blocks.begin(), r.blocks.end(), [](auto &b) { return b.ok; }) ? okus : full ? allus : badus).add(us); keepweak(j, r, known, full); cost = cost ? (cost * 31 + us) / 32 : us; tried++; if (j.h1 > j.h0) holed++; vsync += r.sync; bool any = false;
    std::lock_guard l(vm); jobslot = j.run == runs ? j.slot : kNone; if (jobslot != kNone) { if (freshslot == kNone && linkedonce) freshslot = j.slot - 20; if (newest == kNone || j.slot > newest) newest = j.slot; }
    for (auto &b : r.blocks) if (b.ok) {
      any = true; good++; if (j.h1 > j.h0) mended++; lastok = lastread = nowms(); { std::lock_guard g(hm); evm = b.evm; bits[b.bits]++; } if (!b.rec.user.empty()) avrx::user_messages(b.rec.user, [&](const std::vector<uint8_t> &p) { if (!p.empty()) heardfrom(p); });
      const std::vector<uint8_t> user = b.rec.user; const bool neu = lv.push(b.rec.seq, b.rec.data, b.rec.data.size() + b.rec.user.size() + 3 >= size_t(1120 * b.bits), j.slot * 4 + j.blk); if (neu && out.message && !user.empty()) avrx::user_messages(user, [&](const std::vector<uint8_t> &p) { if (!p.empty()) out.message(p); }); if (!neu) stale++; else { stale = 0; lastnew = nowms(); fresh++; linkedonce = true; if (jobslot != kNone && jobslot > freshslot) freshslot = jobslot; freshturn[size_t(j.turn)]++; bestturn = int(std::max_element(freshturn.begin(), freshturn.end()) - freshturn.begin()); }
      seqs[j.set].insert(b.rec.seq); setn[j.set] = int(seqs[j.set].size()); }
    if (!seqs.empty() && seqs.rbegin()->first > j.set + 100) { seqs.clear(); setn.clear(); } // the link began anew
    while (seqs.size() > 40) { setn.erase(seqs.begin()->first); seqs.erase(seqs.begin()); }
    if (any) { const double d = r.sym0 / 20 - (190 - 2 * 2304 / 22.4 - j.blk * 12 * 2304 / 22.4) ; toff = std::clamp(double(toff) + .05 * (j.off + d - toff), o.send ? -600. : -9000., o.send ? 600. : 9000.); // where the burst lies against the slot
      nfail = 0; wide = false; if (const double cs = double(r.cfo) * 2048 / 22.4e6; !full && std::abs(cs - shift) > .6) shift = int(std::lround(cs)); /* it drifts with the VTX's temperature: all decoders follow */ if (full) { const int sh = int(std::lround(double(r.cfo) * 2048 / 22.4e6)); if (sh != shift) note("carrier step " + std::to_string(sh)); shift = sh; wide = false; } } else if (j.h1 > j.h0) ; else if (++nfail > 400) nfail = 0, wide = false; else if (nfail < 60) wide = false;
    // 220: wanted strength, as 200 in engine.cpp.
    if (r.sync && r.rms[0] > 0) rm.push_back(std::max(r.rms[0], r.rms[1])); if (rm.size() >= 40) { std::nth_element(rm.begin(), rm.begin() + 30, rm.end()); const float db = 20 * std::log10(rm[30] / 220); level = rm[30]; rm.clear(); if (gwait > 0) gwait--; else if (std::abs(db) > 3) { want_igi = std::clamp(int(want_igi) + std::clamp(int(std::lround(db * .8f)), -8, 8), kLeast, 0x54); gwait = 1; } }
    if (any) antennas(r.rms[0], r.rms[1]);
    if (j.h1 <= j.h0 && linkedonce && (any || r.sync || known)) autorate(any, evm); return r.sync && !any;
  }
  int64_t jobslot = kNone; double agesum = 0, agemax = 0; int agen = 0; // under vm: from the slot's start on the air to the picture handed on
  void aged() { if (jobslot == kNone) return; int64_t a; { std::lock_guard l(cm); a = host5() + ahead - first5 - jobslot * int64_t(kP5); } const double ms = double(a) / 5000; if (ms < 0 || ms > 5000) return; agesum += ms; agemax = std::max(agemax, ms); agen++; }
  std::map<int64_t, std::set<int>> seqs; // under vm
  struct Rate { int64_t t = 0; uint64_t pics = 0, bytes = 0; } rate;
  int livesaid = 0; std::atomic<int> mostwait{0};
  void livestatus() {
    std::lock_guard l(vm); const int64_t t = nowms(); const double d = rate.t ? double(t - rate.t) / 1000 : 1; const auto &F = lv.fix; char b[1400]; std::string tl; for (char c : tel) tl += c == '"' ? ' ' : c;
    std::snprintf(b, sizeof b, "{\"ev\":\"live\",\"link\":%s,\"i\":%lld,\"fps\":%.1f,\"mbit\":%.2f,\"pics\":%llu,\"keys\":%llu,\"rows\":%llu,\"rows_ok\":%llu,\"lost_pics\":%llu,\"odd\":%llu,\"got\":%llu,\"lost\":%llu,\"dup\":%llu,\"tried\":%llu,\"good\":%llu,\"skipped\":%llu,\"dropped\":%llu,\"turns\":[%llu,%llu,%llu],\"cost_us\":%d,\"step\":%d,\"evm\":%.1f,\"level\":%.0f,\"igi\":%d,\"sent\":%llu,\"missed\":%llu,\"relinks\":%lld,\"banks\":%llu,\"gaps\":%llu,\"runs\":%d,\"off_us\":%.0f,\"spared\":%llu,\"gapped\":%llu,\"mended\":%llu,\"air_ms\":%.1f,\"air_max\":%.0f,\"w\":%d,\"h\":%d,\"tel\":\"%s\"}",
      t - lastread < 1000 ? "true" : "false", (long long)(slot - f0), double(lv.pictures() - rate.pics) / d, double(lv.bytes - rate.bytes) * 8e-6 / d, (unsigned long long)lv.pictures(), (unsigned long long)F.keys, (unsigned long long)F.rows, (unsigned long long)F.got_rows, (unsigned long long)F.lost_pics, (unsigned long long)F.odd, (unsigned long long)lv.got, (unsigned long long)lv.lost, (unsigned long long)lv.dup, (unsigned long long)tried, (unsigned long long)good, (unsigned long long)skipped, (unsigned long long)dropped, (unsigned long long)freshturn[0], (unsigned long long)freshturn[1], (unsigned long long)freshturn[2], int(cost), int(askstep), float(evm), float(level), int(want_igi), (unsigned long long)sent, (unsigned long long)missed, (long long)relinks, (unsigned long long)bankn, (unsigned long long)gapn, int(runs), double(toff), (unsigned long long)spared, (unsigned long long)holed, (unsigned long long)mended, agen ? agesum / agen : 0., agemax, lv.width, lv.height, tl.c_str());
    if (++livesaid % 10 == 0) note("decoding: read " + okus.take() + "; not read " + badus.take() + "; searched " + allus.take() + "; most waiting " + std::to_string(mostwait.exchange(0))); agesum = agemax = 0; agen = 0; rate = {t, lv.pictures(), lv.bytes}; js(b);
  }
  // 220: end of the proven beginning of a link, see engine.cpp, kDivFrom. 2 s: [C] the VTX's own timer.
  // Whether slot s of this link carries a beacon: every slot up to number 220, then every third.
  // The VTX repeats its last blocks until it hears the next call, and lets go after 2 s without one: when only old blocks come, call in every slot.
  std::atomic<uint32_t> vtxid{o.vtx}; std::atomic<bool> foreign{false}, idsread{false}; int holds = 0; bool chosen = false, linkedonce = false; std::atomic<int64_t> lastover{0}; // the VTX that is called; sender's; under vm: new blocks have come on this link; decoding fell behind
  const int div = o.pace >= 2 ? 1 : o.pace == 1 ? 2 : kDiv; // a call every so many slots, once linked
  uint64_t sync0 = 0, good0 = 0; // sender's
  int64_t behind() const { const int64_t f = freshslot, n = newest; return f == kNone || n == kNone || nowms() - lastover < 500 ? 0 : (n - f) * 7163 / 1000; } // ms
  bool deaf() const { return behind() > 120; }
  int dry = 0; uint64_t drygood = 0, fresh0 = 0; std::atomic<bool> relink{false}; // relink: calling a VTX that may still be sending
  void anew(int64_t s, int wait, int64_t &p0) { fresh0 = fresh; relink = good > 0; relinks++; deafsince = 0; chosen = false; holds = 0; sync0 = vsync; good0 = good; freshslot = newest = kNone; p0 = s + wait; f0 = p0; lastok = nowms(); std::lock_guard l(vm); linkedonce = false; lv.restart(); }
  // The burst of the slot after a call is new, and comes again when no call follows. So where a gap in the capture is due on a burst, no call: it comes twice.
  std::mutex bm; avrx::Beat beat; std::atomic<uint64_t> spared{0};
  bool due(int64_t sl) { const double n0 = kFirstN + double(sl) * kSlotN + (1304 + toff) * 20, n1 = n0 + 4 * 12 * 2304 / 22.4 * 20; std::lock_guard l(bm); return beat.on(n0 / double(kBankN), n1 / double(kBankN)); }
  // [M] two banks are lost every 102 ms, in step with something in the chip that is not understood.
  bool calls(int64_t i) { if (i < 0) return false; if (i < 220 || deaf()) return true; if (div == 1 && o.pace == 2 && i > 320 && !nocall && due(f0 + i)) { nocall = true; spared++; return false; } nocall = false; return (i - 220) % div == 0; }
  bool nocall = false; // sender's: never two in a row

  avrx::BeaconMessage message(avrx::BeaconKind k, int i, int arg, int var, int step = 2, const std::vector<uint8_t> &e = {}) const {
    avrx::BeaconPlan b; b.channel_mhz = o.channel_mhz; b.goggles = o.goggles; b.vtx = vtxid; b.mcs = step; // 2 asks for QPSK: the easiest to read
    auto m = avrx::beacon_message(b, k, i, arg, e);
    if (var) { // as this person's Goggles X send it: second channel = channel, byte 6 = 1, bytes 13-16 = 01 00 03 02
      const int a = o.channel_mhz - 4900; m[9] = uint8_t((a >> 8 & 3) | 0x0c | (a & 15) << 4); m[10] = uint8_t(0x40 | (a >> 4 & 15)); m[6] = 1; m[13] = 1; m[14] = 0; m[15] = k == avrx::BeaconKind::Search ? 6 : 3; m[16] = 2; }
    return m;
  }

  void sender() {
    // + 2.5 MHz: the beacon's centre against the video's [M].
    auto *dev = device; avrx::BeaconMaker mk(o.centre_mhz == o.channel_mhz ? 0 : (o.channel_mhz - o.centre_mhz) * 1e6 + 2.5e6 + o.fine_hz);
    if (!mk.ok()) { fail("the beacons could not be made"); return; }
    const auto tap = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/40/SGI"), true);
    std::vector<int> order; for (int s = 1; s < 128; s++) if (s != 71) order.push_back(s);
    // Realtek's usual suspects first: all ones, 0x5d (IEEE's example), then the rest
    for (int s : {93, 127, 1}) { order.erase(std::find(order.begin(), order.end(), s)); order.insert(order.begin(), s); }
    int run = -1; int64_t last = -1, p0 = 0; size_t at = 0; int pass = 0, tries = 0, linktry = 0; std::vector<int> cand; size_t ci = 0; std::vector<std::pair<int64_t, int>> hist; /* from which slot each seed was sent */ Phase after = Link; int made = 0; uint64_t b0 = 0, seen = 0;
    auto go = [&](Phase p, int64_t s) { phase = p; p0 = s + 1; { std::lock_guard l(hm); heard.clear(); } if (p == Scan) hist.push_back({p0, seed}); link0 = p == Link ? p0 : -1; if (p == Link) b0 = blocks; status(); };
    std::vector<uint8_t> next; int64_t nextfor = -1; Phase nextph = Over;
    auto make = [&](int64_t i) -> std::vector<uint8_t> { // the USB block for beacon i of this phase, or nothing
      const Phase p = Phase(phase.load()); if (p == Listen || p == Quiet || p == Over) return {};
      if (made != seed) { mk.reseed(seed); made = seed; }
      if (p == Live && !calls(i)) return {}; std::vector<uint8_t> el; if (p == Live && i >= 320) { std::lock_guard l(cmdm); if (!cmds.empty()) { el = std::move(cmds.front()); cmds.pop_front(); } }
      const auto m = p == Live && i >= 150 ? message(avrx::BeaconKind::Connected, int(i), int(i - 150), 0, askstep, el) : p == Link && i >= 150 ? message(avrx::BeaconKind::Connected, int(i), int(i - 150), variant) : message(avrx::BeaconKind::Search, int(i), 0, variant);
      const auto b = mk.packet(m); if (b.empty()) return {};
      std::vector<uint8_t> f(tap); f.insert(f.end(), b.begin(), b.end());
      std::vector<uint8_t> u(jaguar2::TXDESC_SIZE_8822B + b.size(), 0); if (!dev->build_tx_block(f.data(), f.size(), u.data(), 0)) return {}; mark(u, ways[way]); return u;
    };
    while (!stop && !done) {
      int64_t now = -1; { std::unique_lock l(cm); cc.wait_for(l, std::chrono::milliseconds(50), [&] { return ticks != seen; }); seen = ticks; if (pos5 >= 0) now = host5() + ahead - first5; if (run != runs) { run = runs; last = -1; } }
      if (now < 0) continue;
      const int64_t s = now / kP5, ph = now % kP5;
      if (last < 0 && phase == Live && moved != kNone) { p0 -= moved; f0 = p0; moved = kNone; freshslot = newest = kNone; last = s; next.clear(); lastok = nowms(); resumed = nowms(); note("going on with the link in step"); continue; }
      if (last < 0) { hist.clear(); last = s; go(Phase(phase.load()), s); continue; } // (also after a restart of the capture: this step again)
      // 1.8 to 5.4 ms after the slot's start: the gate is closed again, and there is time before the next one opens (see engine.cpp).
      if (s <= last || ph < 8800 || ph > 27000) continue;
      if (s > last + 1) missed += uint64_t(s - last - 1); last = s; slot = s;
      const int64_t i = s - p0; Phase p = Phase(phase.load()); if (i < 0) { next.clear(); if (i == -1 && p == Live) { next = make(0); nextfor = s + 1; nextph = p; } continue; }
      if (!next.empty() && nextfor == s && nextph == p) { if (o.send && !(p == Live && pause(s))) put(ep, next.data(), next.size()); sent++; next.clear(); }
      bool ans = false; int64_t hslot = 0; { std::lock_guard l(hm); for (auto &h : heard) if (h.run == run && (p == Scan || h.slot >= p0)) { if (!ans || h.slot < hslot) hslot = h.slot; ans = true; } }
      if (ans && p != Listen) want(3);
      switch (p) {
      case Listen: if (i == 80 && o.send && (ans || synced >= 5 || pulsing())) { fail("a goggles or VTX link is already on this channel. Turn the goggles off and leave the VTX on"); return; } if (i >= 84) { noise = level.load(); if (o.live) { go(Live, s); f0 = p0; lastok = nowms(); std::lock_guard l(vm); lv.restart(); } else go(Base, s); } break;
      case Live: if (!o.send) { // nothing is sent; the burst may lie anywhere in the slot, so the window goes round until something is read
          if (idsread) { fail("IDs read"); return; } if (i > 12000) { fail("no linked goggles and VTX were heard on this channel"); return; }
          if (nowms() - lastok > 1500 && i % 60 == 0) toff = -1300 + 1200 * double((i / 60) % 6); break; }
        if (const int64_t rt = resumed; rt) { if (lastok > rt + 200) { note("the link held, after " + std::to_string(lastok - rt) + " ms"); resumed = 0; } else if (nowms() - rt > (kicked ? 900 : 1500)) { resumed = 0; const bool gone = deafsince && nowms() - deafsince > 2300; note("the link did not hold, calling the VTX again"); anew(s, gone ? 30 : 340, p0); break; } }
        if (foreign) { fail("this video belongs to another link on the channel. If your goggles are on, turn them off, then start again"); return; }
        if (relink && !chosen && fresh - fresh0 >= 16) { chosen = true; relink = false; p0 = s - 150; f0 = p0; note("the VTX is still sending: going on with it"); break; }
        if (i >= 60 && i < 150 && !chosen) { std::lock_guard l(hm); uint32_t id = 0; for (auto &h : heard) if (h.run == run && h.slot >= p0 && h.gog == o.goggles && h.vtx) { id = h.vtx; if (id == vtxid) break; } if (id && (id == vtxid || i >= 140)) { chosen = true; char b[96]; if (id != vtxid) { std::snprintf(b, sizeof b, "{\"ev\":\"vtx\",\"id\":\"%08x\"}", id); vtxid = id; js(b); note("another VTX of these goggles answered: calling that one"); } else note("the VTX answered with its ID"); } }
        // 150 searching beacons come first, so at 144 it is decided whether to go on to the linked ones.
        if (i >= 144 && i < 150 && !chosen && holds < 6) { holds++; p0 += 128; f0 = p0; break; } // no answer yet: search on, instead of calling a VTX that is not listening
        if (i > 840 && !chosen && good == good0) { anew(s, 5, p0); break; }
        if (i > 560 && i < 840 && good == good0 && vsync - sync0 >= 40) { note("the VTX answers but sends no video yet, calling again"); anew(s, 100, p0); break; }
        // [M, 6] the VTX sends its answer again and again once it has let go; missing that cost 6 s.
        if (i > 420 && nowms() - waits < 200 && nowms() - lastnew > 300) { waits = 0; note("the VTX has let go of us and answers: calling it"); anew(s, 5, p0); break; }
        if (i > 420 && freshslot != kNone && !resumed) { const int64_t d = behind();
          if (!deafsince && d > 120 && stale >= 12) { deafsince = nowms() - d; kicked = false; deafs++; }
          if (deafsince && d < 60) { if (deafs <= 40) note("the VTX hears us again after " + std::to_string(nowms() - deafsince) + " ms" + (kicked ? ", with a new start of the capture" : "")); deafsince = 0; }
          // [M, 7] few dropouts only: calling on through a fade was better than being silent for 2.4 s.
          if (deafsince && nowms() - deafsince > 600) { note("the VTX repeats itself, so it does not hear us: searching for it anew"); anew(s, 5, p0); break; } }
        if (i > (i < 3000 && !good ? 2800 : 840) && nowms() - lastok > (good ? 3000 : 20000)) { if (good != drygood) dry = 0; drygood = good; const bool quiet = ++dry % 3 == 0; note(std::string("no video for a while, calling the VTX again") + (quiet ? " after a pause, so that it starts afresh" : "")); anew(s, quiet ? 340 : 5, p0); /* going silent makes the VTX drop the link: only when calling on did not help twice */ } break;
      case Base: if (i == 8) want(1); if (i == 170) variant = 1; if (i == 100 || i == 335) profile(i > 200); if (ans) { note("the VTX answered with seed 71"); after = Link; go(Quiet, s); } else if (i >= 340) { variant = 0; seed = order[0]; go(Scan, s); } break;
      case Scan: { const int len = pass == 1 ? 150 : 60; if (ans) { cand.clear(); for (size_t k = hist.size(); k-- && cand.size() < 5;) if (hist[k].first <= hslot) cand.push_back(hist[k].second); if (cand.empty()) cand.push_back(seed); ci = 0; note("an answer near seed " + std::to_string(cand[0]) + ", checking"); after = Confirm; go(Quiet, s); break; }
        if (i >= len) { if (++at >= order.size()) { at = 0; if (++pass > 2) { fail("no answer from the VTX with any seed"); return; } variant = pass == 2; } seed = order[at]; p0 = s + 1; hist.push_back({p0, seed}); status(); } break; }
      case Quiet: if (i >= 345) { if (after == Confirm) seed = cand[ci]; go(after, s); } break;
      case Confirm: if (ans) { note("seed " + std::to_string(int(seed)) + " confirmed"); after = Link; go(Quiet, s); } else if (i >= 250) { if (++ci >= cand.size()) { if (++tries > 3) { fail("answers were seen, but not again"); return; } at = std::min(at + 1, order.size() - 1); seed = order[at]; go(Scan, s); } else { after = Confirm; go(Quiet, s); } } break;
      case Link: if (i > 300 && blocks - b0 >= 12) want(2); if (i >= 1400) { if (blocks - b0 < 12 && ++linktry < 3) { variant = linktry == 2 ? !variant : int(variant); after = Link; note("no steady video yet, calling again"); go(Quiet, s); break; } finish(blocks - b0 >= 12); return; } break;
      default: break; }
      if (s % 28 == 0 && p != Live) status(); if (s % 140 == 0 && p == Live) livestatus();
      p = Phase(phase.load()); const int64_t ni = s + 1 - p0; next.clear(); if (ni >= 0) { next = make(ni); nextfor = s + 1; nextph = p; }
    }
  }
  bool pulsing() const { // a running link: 5 ms on, 0.5 ms off, in step with the slots
    double lo = 1e30, hi = 0; for (size_t b = 0; b < kBins; b++) { const double v = prof[0][b] / std::max(1u, profn[0][b]); lo = std::min(lo, v); hi = std::max(hi, v); } return hi > 20 * lo; }
  void fail(const std::string &s) { why = s; done = true; }
  void finish(bool ok) { why = ok ? "video" : "answers, but no video"; const auto t = clk::now(); while (recwant == 2 && !stop && clk::now() - t < std::chrono::seconds(3)) std::this_thread::sleep_for(std::chrono::milliseconds(20)); done = true; }
  void profile(bool second) {
    std::ostringstream s; s << "{\"ev\":\"labprofile\",\"late\":" << second; const char *nm[4] = {"off_a", "off_b", "on_a", "on_b"};
    for (int k = 0; k < 4; k++) { s << ",\"" << nm[k] << "\":["; for (size_t b = 0; b < kBins; b++) s << (b ? "," : "") << std::lround(100 * std::log10(prof[k / 2][b + (k % 2) * kBins] / std::max(1u, profn[k / 2][b]) + 1e-3)) / 10.; s << "]"; }
    js(s.str() + "}");
  }
  void status(const char *ev = "labstatus") {
    std::ostringstream s; { std::lock_guard l(hm); s << "{\"ev\":\"" << ev << "\",\"phase\":\"" << phase_name(Phase(phase.load())) << "\",\"seed\":" << seed << ",\"variant\":" << variant << ",\"sent\":" << sent << ",\"missed\":" << missed << ",\"runs\":" << runs << ",\"looked\":" << looked << ",\"busy\":" << busy << ",\"synced\":" << synced << ",\"replies\":" << replies << ",\"vsync\":" << vsync << ",\"blocks\":" << blocks << ",\"evm\":" << std::lround(evm * 10) / 10. << ",\"noise\":" << std::lround(noise * 10) / 10. << ",\"level\":" << std::lround(level * 10) / 10. << ",\"igi\":" << want_igi << ",\"bits\":{"; bool f = true; for (auto &b : bits) { s << (f ? "" : ",") << "\"" << b.first << "\":" << b.second; f = false; } s << "}"; }
    js(s.str() + (why.empty() ? "" : ",\"why\":\"" + why + "\"") + "}");
  }

  void decoder(int id) {
    auto vd = std::make_unique<VDec>(tables_bin, tables_bin_len); auto rd = std::make_unique<avrx::ReplyDecoder>(); const int off = o.channel_mhz - o.centre_mhz; vd->mix20 = off;
    std::vector<cf> a(kWin), b(kWin);
    while (!stop && !done) {
      Job j; { std::unique_lock l(qm); qc.wait_for(l, std::chrono::milliseconds(100), [&] { return stop || done || !q.empty(); }); if (stop || done) return; if (q.empty()) continue; auto it = q.begin(); if (auto k = std::find_if(q.begin(), q.end(), [](const Job &x) { return !x.live; }); o.live && k != q.end() && replying < 2) it = k; /* an answer of the VTX comes first, but two at a time: they are slow */ else if (o.live) { if (auto v = std::find_if(q.begin(), q.end(), [](const Job &x) { return x.live; }); v != q.end()) it = v; const int b = bestturn; for (auto k = q.begin(); k != q.end(); ++k) if (k->live && k->turn == b) { it = k; break; } } j = std::move(*it); q.erase(it); } // live: new blocks before repeated ones
      if (j.live) { const bool odd = livejob(*vd, j); settle(j.slot * 4 + j.blk); if (odd) answerjob(*rd, j); continue; }
      if (!j.video) {
        struct Count { std::atomic<int> &n; Count(std::atomic<int> &c) : n(c) { n++; } ~Count() { n--; } } count(replying);
        for (size_t i = 0; i < kWin; i++) { const uint64_t w = j.w[i]; a[i] = {float(rec::s12(w)), float(rec::s12(w >> 12))}; b[i] = {float(rec::s12(w >> 24)), float(rec::s12(w >> 36))}; }
        const auto r = rd->decode(a.data(), b.data(), kWin, off * 1e6); synced += rd->info.sync;
        if (r) { replies++; std::lock_guard l(hm); if (r->goggles == o.goggles || r->vtx == o.vtx) heard.push_back({j.run, j.slot, r->vtx, r->goggles, rd->info.state}); if (replies <= 5) { char t[160]; std::snprintf(t, sizeof t, "{\"ev\":\"labreply\",\"slot\":%lld,\"state\":%d,\"known\":%d,\"cfo\":%.0f}", (long long)j.slot, rd->info.state, int(r->goggles == o.goggles && r->vtx == o.vtx), rd->info.cfo_hz); js(t); } }
      } else {
        for (auto &w : j.w) { const uint64_t bi = w >> 24 & 0xfff, bq = w >> 36 & 0xfff; w = (w & 0xffffff) | bq << 32 | bi << 44; }
        const auto r = vd->shot(j.w.data(), int(kWin) - 64); vsync += r.sync; std::lock_guard l(hm);
        for (auto &x : r.blocks) { if (x.ok) { blocks++; bits[x.bits]++; evm = x.evm; } else vbad++; }
        if (r.sync && r.blocks.empty()) bits[0]++;
      }
      (void)id;
    }
  }

  RtlJaguar2Device *device = nullptr; int ep = 5; std::unique_ptr<Session> ses;
  // How the chip is taken over and the packets are queued; the first way whose packets leave while it captures is kept.
  struct Way { const char *name; bool soft, ready, nofb; int again; int q; uint8_t close; bool nocs; }; // again: 1 queues, 2 whole MAC set up again
  static constexpr Way ways[] = {{"management queue", false, false, false, 0, 0x12, 0x10, false}, {"no rate fallback", false, false, true, 0, 0x12, 0x10, false}, {"high queue", false, false, false, 0, 0x11, 0x20, false}, {"best effort queue", false, false, true, 0, 0x00, 0x04, false}, {"voice queue", false, false, true, 0, 0x06, 0x01, false}, {"queues set up again", false, false, false, 1, 0x12, 0x10, false}};
  int way = 0;
  // [M, on the RTL8812EU] otherwise the captures overwrite our packets.
  void pages() { // TX packets use pages 0..1007 of the FIFO: the capture ring starts at page 1024
    auto &io = device->_device; const uint16_t hq = io.rtw_read16(0x0230) & 0xfff, lq = io.rtw_read16(0x0234) & 0xfff, nq = io.rtw_read16(0x0238) & 0xfff, xq = io.rtw_read16(0x023C) & 0xfff; const uint16_t bd = 1008; if (hq + lq + nq + xq + 200 > bd) throw std::runtime_error("unexpected TX page setup");
    io.rtw_write16(0x0240, uint16_t(bd - hq - lq - nq - xq - 1)); io.rtw_write32(0x022C, io.rtw_read32(0x022C) | 1u << 31); for (uint16_t a : {0x0204, 0x0424, 0x0206, 0x0456}) io.rtw_write16(a, bd);
    io.rtw_write8(0x0208, uint8_t(io.rtw_read8(0x0208) | 1)); int n = 1000; while ((io.rtw_read8(0x0208) & 1) && --n) {} if (!n) throw std::runtime_error("TX page list failed"); }
  // At the edge of range, with much gain, calls got stuck in the chip (queue full with gain 29..41, never seen above; not its carrier sense, that made no difference). They pile up, and what leaves then is old: the VTX hears calls of the wrong moment. So the gain is never set below kLeast (the receiver's own noise is 18 steps there, far above the converter's), and when the VTX seems deaf, nothing is queued for a moment, so that the line empties. No register is read for this: the writes that set the gain need the last value read.
  // 0x30 = 48, paragraph 4.
  static constexpr int kLeast = 0x30; int64_t quietfrom = 0; int quiets = 0;
  bool pause(int64_t s) { // slot s: queue nothing?
    if (!deafsince) { quietfrom = 0; return false; } if (!quietfrom) { quietfrom = s; if (++quiets <= 20) note("the VTX seems not to hear us: letting the queue run empty (gain " + std::to_string(int(want_igi)) + ")"); if (o.tx_antenna && txant >= 0) { std::lock_guard l(vm); if (nowms() - txat > 1000 && std::abs(antdb) < 6) sendfrom(1 - txant, "the VTX did not hear the other one"); } }
    // 24 frames = .17 s: [M, 5] what leaves a full queue is up to .15 s old.
    const int64_t d = s - quietfrom; return d < 24; }
  int avail() { int n = 0; try { for (uint16_t a : {0x0230, 0x0234, 0x0238, 0x023C, 0x0240}) n += device->_device.rtw_read32(a) >> 16 & 0xfff; } catch (const std::exception &) { return -1; } return n; }
  void regs(const std::string &what) { auto &io = device->_device; std::string t = "regs " + what + ":"; char b[40]; for (uint16_t a : {0x0100, 0x0204, 0x0208, 0x020C, 0x0210, 0x0230, 0x0234, 0x0238, 0x023C, 0x0240, 0x0400, 0x0404, 0x0408, 0x040C, 0x0410, 0x0414, 0x0418, 0x041C, 0x0420, 0x0424, 0x0454, 0x045C, 0x04C8, 0x0520, 0x0524, 0x0550, 0x0808, 0x0838}) { std::snprintf(b, sizeof b, " %x=%08x", a, io.rtw_read32(a)); t += b; } note(t); }
#ifndef __EMSCRIPTEN__
  // Without waiting for each packet: a blocked send would stop the thread that also has to steer.
  std::unique_ptr<SendPipe> pipe;
  void put(int e, const uint8_t *d, size_t n) { if (pipe) pipe->send(e, d, n); else if (out.send) out.send(e, d, n); }
  void shut() { pipe.reset(); ses.reset(); }
#else
  void put(int e, const uint8_t *d, size_t n) { out.send(e, d, n); }
  void shut() { ses.reset(); }
#endif
  void open_radio(bool own = true) {
    quietfrom = 0;
    Cpu8822b::resident = own; if (own) jaguar2::fw_override_8822b = Cpu8822b::resident_firmware(); else jaguar2::fw_override_8822b.clear();
    shut(); ses = std::make_unique<Session>(lg); Session &s = *ses; OpenOpts oo; oo.pid = kPid8812bu; oo.bw = 40; oo.offset = 1; oo.channel = (o.centre_mhz - 5000) / 5 - 2; oo.thermal_track = false; oo.sys_fd = o.fd;
    // The same limits as for the other adapter: nothing above 5905 MHz and nothing in the weather radar's band.
    if (o.centre_mhz % 5 || o.centre_mhz < 5675 || o.centre_mhz > 5885) throw std::runtime_error("this frequency is not allowed, nothing was sent");
    s.open(oo); if (!s.superspeed()) throw std::runtime_error("the adapter is on USB 2; it needs a USB 3 port");
    device = dynamic_cast<RtlJaguar2Device *>(s.radio()); if (!device) throw std::runtime_error("this adapter is not an RTL8812BU");
    int want = std::clamp(o.power, 0, 40); if (o.capped) { const int cal = device->GetTxPowerState().mcs7_index, top = cal > 0 ? std::clamp(cal, 12, 40) : 24; want = std::min(want, top); js("{\"ev\":\"power\",\"index\":" + std::to_string(want) + ",\"max\":" + std::to_string(top) + ",\"calibrated\":" + std::to_string(cal) + "}"); }
    device->SetTxPowerIndexOverride(want); if (device->GetTxPowerState().mcs7_index != want) throw std::runtime_error("the adapter did not take the power setting, nothing was sent");
#ifndef __EMSCRIPTEN__
    if (!out.send) pipe = std::make_unique<SendPipe>(s.handle(), s.context());
#endif
    auto &io = device->_device; { uint8_t d[64] = {}; ep = device->tx_ep_for(d) & 15; } pages();
    // The window for the random waiting time to 0 [802.11 calls it CW].
    for (uint16_t a : {0x500, 0x504, 0x508, 0x50c}) { const uint32_t v = io.rtw_read32(a); io.rtw_write32(a, v & 0xffff00ffu); } // no random wait
    io.rtw_write8(0x0550, uint8_t((io.rtw_read8(0x0550) & ~0x08) | 0x10)); // the chip's own beacon timer off: it held the program up every 102.4 ms (found by AVATAR-OPENRF)
  }
  void again(int n) { // the vendor's queue or MAC set-up once more, and then ours on top
    if (!n) return; auto &io = device->_device; if (!(n == 1 ? device->_macinit.init_trx_cfg(true) : device->_macinit.init_mac_cfg(CHANNEL_WIDTH_40))) throw std::runtime_error("the MAC could not be set up again"); pages();
    io.rtw_write16(0x0100, uint16_t(io.rtw_read16(0x0100) | 0x8A)); io.rtw_write8(0x0290, 14); io.rtw_write8(0x010C, uint8_t(io.rtw_read8(0x010C) & ~4u)); io.rtw_write32(0x0608, (io.rtw_read32(0x0608) | 0x80000u) & ~0xFFFFu); for (uint16_t a : {0x06A0, 0x06A2, 0x06A4}) io.rtw_write16(a, 0);
    for (uint16_t a : {0x500, 0x504, 0x508, 0x50c}) io.rtw_write32(a, io.rtw_read32(a) & 0xffff00ffu); }
  StreamCfg setup(const Way &w, unsigned pulse) {
    Cpu8822b::no_reset = w.soft; Cpu8822b::say_ready = w.ready;
    StreamCfg c; c.la.rate_sel = 2; c.la.igi = want_igi; c.la.no_cca = true; c.la.dfir = 40; /* +-10..20 MHz folds in: the video lies at +8 */ c.la.dma_type = kDmaBothPaths8822b; c.depth = 512; c.guard_us = kGuardUs; c.drop_late = true; c.skip_late_us = 180; c.live_igi = &want_igi; if (o.live && o.send && o.tx_antenna) c.live_tx = &txant; c.rxdma_pulse_us = pulse;
    // 8000 = 1.6 ms: longer than one beacon packet.
    c.tx_period5 = kP5; c.tx_open5 = 8000; c.tx_close = w.close;
    c.before_start = [this, w] { auto &io = device->_device; again(w.again); if (w.nocs) { io.rtw_write32(0x0520, (io.rtw_read32(0x0520) & 0xff00ffffu) | 0xC000u); io.rtw_write32(0x0524, io.rtw_read32(0x0524) & ~(1u << 11)); } io.rtw_write8(0x0522, w.close); };
    return c;
  }
  void mark(std::vector<uint8_t> &u, const Way &w) { if (u.empty()) return; SET_TX_DESC_QSEL_8822B(u.data(), w.q); if (w.nofb) SET_TX_DESC_DISDATAFB_8822B(u.data(), 1); jaguar2::cal_txdesc_chksum_8822b(u.data()); }
  int ep_of(const Way &w) { return w.q < 4 ? device->_device.nth_bulk_out_ep(2) & 15 : w.q < 8 ? device->_device.nth_bulk_out_ep(1) & 15 : ep; }
  std::vector<uint8_t> block(std::vector<uint8_t> b, const Way &w) { // a frame as the USB block the chip wants
    auto f = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/40/SGI"), true); f.insert(f.end(), b.begin(), b.end()); std::vector<uint8_t> u(jaguar2::TXDESC_SIZE_8822B + b.size(), 0); if (!device->build_tx_block(f.data(), f.size(), u.data(), 0)) u.clear(); mark(u, w); return u; }
  // Sends three packets with the queues open and tells whether they leave.
  bool leaves(const std::vector<uint8_t> &u, int e, int all, const std::string &what) {
    device->_device.rtw_write8(0x0522, 0); int low = all, now = all; const auto t = clk::now(); for (int k = 0; k < 3; k++) if (o.send) put(e, u.data(), u.size()); double ms = 0; do { now = avail(); low = std::min(low, now); ms = std::chrono::duration<double, std::milli>(clk::now() - t).count(); } while (!stop && ms < 200 && (ms < 60 || now < all));
    const bool ok = now >= all; note("check, " + what + ": lowest " + std::to_string(low) + " of " + std::to_string(all) + " pages, after " + std::to_string(int(ms)) + " ms " + std::to_string(now) + (!ok ? ", STUCK" : low < all ? ", sent" : ", nothing seen")); return ok && (low < all || !o.send); }
  std::vector<uint8_t> beacon() { avrx::BeaconMaker mk((o.channel_mhz - o.centre_mhz) * 1e6 + 2.5e6 + o.fine_hz); auto b = mk.packet(message(avrx::BeaconKind::Search, 1, 0, 0)); if (b.empty()) throw std::runtime_error("the beacons could not be made"); return b; }
  bool capture_check(int k) { // way k: six packets while the stream runs
    const Way &w = ways[k]; const auto u = block(beacon(), w); const int e = ep_of(w), all2 = avail(), pub0 = device->_device.rtw_read32(0x0240) >> 16 & 0xfff; int low = all2, now = all2, sentn = 0; double peak = 0, sum = 0; uint64_t nsum = 0; bool said = false; double base = 1e18; std::vector<std::array<int64_t, 3>> hits; double late = 0; uint32_t skipped = 0;
    const auto st = Stream8822b(*ses, setup(w, 100)).run([&](const uint8_t *bank, const BankInfo &bi) {
      for (size_t i = 0; i < kBankN; i += 512) { double x2 = 0; for (size_t j = 0; j < 512; j += 8) { uint64_t v; std::memcpy(&v, bank + 8 * (i + j), 8); for (int c = 0; c < 4; c++) { const double x = rec::s12(v >> (12 * c)); x2 += x * x; } } x2 /= 64; sum += x2; nsum++; if (bi.seq > 60) peak = std::max(peak, x2); if (bi.seq == 50) base = sum / nsum; const double at = double(bi.seq) * kBankN + double(i) - kFirstN; if (sentn && x2 > 4 * base && at > 0) { const int64_t sl = int64_t(at / kSlotN); if (hits.empty() || hits.back()[0] != sl) hits.push_back({sl, int64_t(at - sl * kSlotN) / 20, 0}); hits.back()[2]++; } }
      late = std::max(late, bi.late_us);
      if (bi.seq > 60 && sentn < 6 && bi.seq % 40 == 0) { sentn++; if (o.send) put(e, u.data(), u.size()); }
      if (bi.seq > 60 && bi.seq % 9 == 7) { const int pub = device->_device.rtw_read32(0x0240) >> 16 & 0xfff; low = std::min(low, all2 - pub0 + pub); now = pub < pub0 ? all2 - pub0 + pub : avail(); low = std::min(low, now); }
      if (bi.seq > 600 && now < all2 && !said) { said = true; regs("stuck, " + std::string(w.name)); }
      return !stop && !(bi.seq > 420 && now >= all2) && bi.seq < 900; }, &stop);
    const bool ok = st.error.empty() && st.banks > 350 && now >= all2 && (low < all2 || !o.send); char t[300]; std::snprintf(t, sizeof t, "check, capturing (%d: %s): pages %d, lowest %d, at the end %d%s; strongest 26 us %.1f dB over the average; banks %llu%s%s", k, w.name, all2, low, now, ok ? ", sent" : low < all2 ? ", STUCK" : ", nothing came in", 10 * std::log10((peak + 1e-9) / (sum / std::max<uint64_t>(1, nsum) + 1e-9)), (unsigned long long)st.banks, st.error.empty() ? "" : ", ", st.error.c_str()); note(t); skipped = st.skipped;
    { std::string h = "own signal (slot: us after the gate opens, length): "; for (size_t n = 0; n < hits.size() && n < 14; n++) h += std::to_string(hits[n][0]) + ": " + std::to_string(hits[n][1]) + ", " + std::to_string(std::lround(hits[n][2] * 25.6)) + "; "; note(h + "in all " + std::to_string(hits.size()) + "; banks late by up to " + std::to_string(int(late)) + " us, skipped " + std::to_string(skipped) + ", dropped " + std::to_string(st.drops) + ", stalls " + std::to_string(st.stalls) + ", pulses " + std::to_string(st.rx_pulses)); }
    return ok; }
  // Do packets leave the chip? First as it comes up, then while it captures, each way in turn; if none works, which step of
  // taking the chip over stops them.
  bool check() {
    { uint32_t w[32] = {}; Cpu8822b(ses->reg()).dmem_read(0x9800, w, sizeof w); char b[120]; std::snprintf(b, sizeof b, "the firmware with the streamer inside runs: %s (goes on at %08x, thread %08x)", (w[28] >> 16) == 0x8002 && (w[31] >> 16) == 0x8000 ? "yes" : "NO", w[28], w[31]); note(b); }
    regs("fresh"); const Way &w0 = ways[0];
    if (!leaves(block(beacon(), w0), ep, avail(), "firmware with the streamer inside, no capture")) { open_radio(false); const bool plain = leaves(block(beacon(), w0), ep, avail(), "the plain firmware"); open_radio(); why = plain ? "the changed firmware does not send" : "the chip does not send, even without the capture"; return false; }
    for (int k = 0; k < int(std::size(ways)) && !stop; k++) { if (k) open_radio(); bool ok = false; try { ok = capture_check(k); } catch (const std::exception &e) { note("way " + std::to_string(k) + ": " + e.what()); } if (ok) { way = k; js("{\"ev\":\"labway\",\"way\":" + std::to_string(k) + "}"); why = "sending works while it captures"; return true; } }
    if (!stop) why = "the chip sends, but not while it captures"; return false;
  }
  void run() {
    std::string err; try {
      note("starting the radio"); open_radio(); { const auto ps = device->GetTxPowerState(); note("sending power index " + std::to_string(ps.mcs7_index) + ", endpoint " + std::to_string(ep)); }
      js("{\"ev\":\"labstatus\",\"phase\":\"check\",\"seed\":71,\"replies\":0,\"blocks\":0,\"level\":0,\"noise\":0}");
      if (o.way < 0) { check(); shut(); device = nullptr; done = true; jaguar2::fw_override_8822b.clear(); Cpu8822b::resident = false; status("labdone"); ended = true; return; }
      way = std::min(o.way, int(std::size(ways)) - 1); ep = ep_of(ways[way]);
      note("using way " + std::to_string(way) + ": " + ways[way].name); Session &s = *ses; auto &io = device->_device;
      const int nd = o.live ? std::clamp(int(std::thread::hardware_concurrency()) - kSpare, 2, 10) : 3; plenty = nd >= 7; maxq = nd >= 8 ? 60 : 14; /* a long line is only delay when the processor cannot follow */ if (o.live) { lv.out = [this](const avrx::Bytes &b) { aged(); if (out.video) out.video(b.data(), b.size()); }; note(std::to_string(nd) + " decoders on " + std::to_string(std::thread::hardware_concurrency()) + " processor threads"); }
      for (int k = 0; k < nd; k++) dec.emplace_back([this, k] { urgent(-4); try { decoder(k); } catch (const std::exception &e) { note(e.what()); } });
      tx = std::thread([this] { urgent(-18); try { sender(); } catch (const std::exception &e) { fail(e.what()); } });
      std::vector<uint64_t> ring(kRing * kBankN); std::vector<uint32_t> have(kRing); unsigned pulse = 100; int faults = 0, dead = 0;
      while (!stop && !done) {
        StreamCfg c = setup(ways[way], pulse); if (o.live && phase == Live && f0 != kNone && grid5) c.tx_grid5 = grid5;
        io.rtw_write8(0x0522, ways[way].close); { std::lock_guard l(cm); pos5 = -1; } const int run = ++runs; std::fill(have.begin(), have.end(), 0u); int64_t lastjob = -1, lastlive = -1; uint32_t lastseq = 0; bool any = false; double lvl = 0; int lvln = 0;
        const auto st = Stream8822b(s, c).run([&](const uint8_t *bank, const BankInfo &bi) {
          if (!any) { { std::lock_guard l(bm); beat.reset(); } first5 = bi.first5; kFirstN = first5 * 4.0; if (c.tx_grid5) { moved = gridslot + int64_t(std::lround(double(bi.slot5 - grid5) / kP5)); std::lock_guard l(vm); lv.restart(); } }
          bankn++; if (any && bi.seq != lastseq + 1) { gapn += bi.seq - lastseq - 1; if (gapat && bi.seq > gapat) every[int(bi.seq - gapat)]++; gapat = bi.seq; std::lock_guard l(bm); beat.gap(int64_t(lastseq) + 1); }
          { std::lock_guard l(cm); const bool fresh = pos5 < 0; pos5 = int64_t(bi.seq + 1) * kBank5 + kGuardUs * 5 + int32_t(bi.end5 - bi.due5); const int64_t a = pos5 - host5(); high = !fresh && a > ahead + 5000 ? high + 1 : 0; if (!high || high > 3) ahead = fresh ? a : std::max(ahead - 1, a); else ahead -= 1; ticks++; if (const int64_t gs = (pos5 - first5) / kP5; pos5 > first5) { gridslot = gs; grid5 = bi.slot5 + uint32_t(gs * kP5); if (!grid5) { grid5 += uint32_t(kP5); gridslot++; } } } cc.notify_one();
          uint64_t *w = &ring[bi.seq % kRing * kBankN]; std::memcpy(w, bank, kBankN * 8); have[bi.seq % kRing] = bi.stale ? 0 : bi.seq + 1;
          const Phase p = Phase(phase.load());
          if (p == Listen || p == Base) { const int k = p == Base; for (size_t i = 0; i < kBankN; i += 16) { const double t = double(bi.seq) * kBankN + double(i) - kFirstN; if (t < 0) continue; const size_t bn = std::min(kBins - 1, size_t(std::fmod(t, kSlotN) / kSlotN * kBins)); const uint64_t v = w[i]; const double ai = rec::s12(v), aq = rec::s12(v >> 12), b0 = rec::s12(v >> 24), b1 = rec::s12(v >> 36); prof[k][bn] += ai * ai + aq * aq; prof[k][bn + kBins] += b0 * b0 + b1 * b1; profn[k][bn]++; } }
          if (bi.seq % 16384 == 4000) note("free pages " + std::to_string(avail()));
          if (const int rw = recwant; rw && rec.state() == rec::Recorder::Idle) { rectag = rw == 1 ? "sending" : rw == 2 ? "link" : "answer"; rec.arm(488); }
          rec.bank(reinterpret_cast<const uint8_t *>(w), kBankN, uint32_t(run), bi.seq, any ? bi.seq - lastseq - 1 : 0, bi.stale); any = true; lastseq = bi.seq;
          if (rec.state() == rec::Recorder::Done) { const double first = double(bi.seq - 487) * kBankN; char h[600]; std::snprintf(h, sizeof h, "{\"format\":\"t4u1\",\"tag\":\"%s\",\"channel_hz\":%d000000,\"centre_hz\":%d000000,\"fs\":20000000,\"dfir\":40,\"slot0_sample\":%.0f,\"slot_samples\":%.0f,\"slot\":%lld,\"igi\":%d,\"seed\":%d,\"variant\":%d,\"power\":%d,\"link0\":%lld}", rectag.c_str(), o.channel_mhz, o.centre_mhz, kFirstN + std::ceil((first - kFirstN) / kSlotN) * kSlotN - first, kSlotN, (long long)std::ceil((first - kFirstN) / kSlotN), int(want_igi), int(seed), int(variant), o.power, (long long)link0.load()); out.file(h, rec.data().data(), rec.data().size()); rec.clear(); recwant = 0; }
          // live: every block of every burst, as soon as its samples are in
          if (p == Live) { const double end = double(bi.seq + 1) * kBankN; const double lead = 1494 - 190 + toff; static constexpr double step = 12 * 2304 / 22.4; // us after the slot's start
            if (lastlive < 0) lastlive = int64_t(std::floor((end - kFirstN) / kSlotN)) * 4; for (;; lastlive++) { const int64_t sl = lastlive / 4; const int blk = int(lastlive % 4); const double from = kFirstN + double(sl) * kSlotN + (lead + blk * step) * 20; if (from + kLiveN + 1 > end) break;
              const int64_t li = sl - f0; if (f0 == kNone || li < (o.send && !relink ? 150 : 0)) continue; /* until then the VTX only answers */ if (o.send && li < 150 && blk != 2) continue; /* calling again: one block in four tells whether it still sends */ const uint64_t s0 = uint64_t(from); int lost = 0; int64_t gb = 0, ge = 0; for (uint64_t b = s0 / kBankN; b <= (s0 + kLiveN - 1) / kBankN; b++) if (have[b % kRing] != uint32_t(b) + 1) { if (!lost++) gb = int64_t(b); ge = int64_t(b) + 1; } if (lost > 2 || (lost && ge - gb != lost)) { dropped++; continue; }
              const int h0 = lost ? int(std::max<int64_t>(gb * int64_t(kBankN) - int64_t(s0), 0)) : 0, h1 = lost ? int(std::min<int64_t>(ge * int64_t(kBankN) - int64_t(s0), kLiveN)) : 0; // a part is missing: read what is there
              if (std::min(h1, 3800 + 24686) - std::max(h0, 3800) > 12400) { dropped++; continue; } // more than six of its twelve symbols are gone
              Job j{run, sl, true, std::vector<uint64_t>(kLiveN)}; j.live = true; j.h0 = h0; j.h1 = h1; j.blk = blk; j.off = lead - 1304; const int64_t k3 = li < 220 ? li : li - 220; j.set = li < 220 ? li : 220 + (k3 - bestturn + div) / div; /* a set begins with the turn that brings the new blocks */ j.turn = li < 220 ? 0 : int(k3 % div); for (int i = 0; i < kLiveN; i++) { const uint64_t v = ring[(s0 + uint64_t(i)) % (kRing * kBankN)], bi_ = v >> 24 & 0xfff, bq = v >> 36 & 0xfff; j.w[size_t(i)] = i >= h0 && i < h1 ? 0 : (v & 0xffffff) | bq << 32 | bi_ << 44; }
              std::lock_guard l(qm); waiting = int(q.size()); if (waiting > mostwait) mostwait = int(waiting); if (int(q.size()) > maxq) { lastover = nowms(); dropped++; const int b2 = bestturn; auto k = std::find_if(q.begin(), q.end(), [&](const Job &x) { return x.turn != b2; }); if (k == q.end()) k = q.begin(); if (k->live) if (auto x = pending.find(k->slot * 4 + k->blk); x != pending.end()) pending.erase(x); q.erase(k); } if (j.live) pending.insert(lastpos = j.slot * 4 + j.blk); q.push_back(std::move(j)); qc.notify_one(); }
            if (f0 == kNone || !o.send || gridslot - f0 > 155) return !stop && !done && !again_.exchange(false); }
          // looks at one piece of a slot, once its samples are in: behind the beacon, where the VTX answers, and further on by turns
          const double endn = double(bi.seq + 1) * kBankN; const int64_t js_ = int64_t(std::floor((endn - kFirstN) / kSlotN)) - 1;
          if (js_ > lastjob && js_ >= 0) { lastjob = js_; static constexpr double at_us[4] = {1220, 2450, 1220, 3680}; const double from = kFirstN + double(js_) * kSlotN + at_us[js_ & 3] * 20; const uint64_t f0 = uint64_t(from); bool ok = true; for (uint64_t b = f0 / kBankN; b <= (f0 + kWin) / kBankN; b++) ok &= have[b % kRing] == uint32_t(b) + 1;
            if (ok) { double e = 0, ma = 0, mb = 0, na = 0, nb = 0; int n = 0; for (size_t i = 0; i < kWin; i += 32, n++) { const uint64_t v = ring[(f0 + i) % (kRing * kBankN)]; const double x[4] = {double(rec::s12(v)), double(rec::s12(v >> 12)), double(rec::s12(v >> 24)), double(rec::s12(v >> 36))}; e += x[0] * x[0] + x[1] * x[1] + x[2] * x[2] + x[3] * x[3]; ma += x[0]; mb += x[1]; na += x[2]; nb += x[3]; } e = e / n - (ma * ma + mb * mb + na * na + nb * nb) / n / n; const float r = float(std::sqrt(std::max(e, 0.)));
              looked++; if (p == Listen) level = level == 0 ? r : level * .9f + r * .1f; const float nz = noise * std::max(.6f, float(std::pow(10., .95 * (igi0 - want_igi) / 20))); const bool loud = p == Listen ? false : r > 1.6f * nz; if (loud) { busy++; level = level * .8f + r * .2f; if (r > 6 * nz) { lvl += r; lvln++; } }
              const bool vid = p == Link && slot - link0 > 200; if (loud || (p == Listen && js_ % 4 == 0)) { std::lock_guard l(qm); if (o.live ? std::count_if(q.begin(), q.end(), [](const Job &x) { return !x.live; }) < 2 : q.size() < 6) { Job j{run, js_, vid, std::vector<uint64_t>(kWin)}; for (size_t i = 0; i < kWin; i++) j.w[i] = ring[(f0 + i) % (kRing * kBankN)]; q.push_back(std::move(j)); qc.notify_one(); } }
              if (lvln >= 40) { const double m = lvl / lvln; lvl = lvln = 0; if (p == Link || p == Confirm) { const int g = int(std::lround(20 * std::log10(m / 280) / .95)); if (std::abs(g) > 3) want_igi = std::clamp(int(want_igi) + std::clamp(g, -8, 8), 0x1c, 0x50); } } } }
          return !stop && !done; }, &stop);
        gapat = 0; if (o.live) { std::vector<std::pair<int, int>> v; for (auto &x : every) v.push_back({x.second, x.first}); std::sort(v.rbegin(), v.rend()); std::string t = "capture: banks " + std::to_string(st.banks) + ", dropped " + std::to_string(st.drops) + ", of them skipped by the chip " + std::to_string(st.skipped) + ", odd trailers " + std::to_string(st.oddtrailers) + ", stalls " + std::to_string(st.stalls) + ", pulses " + std::to_string(st.rx_pulses) + ", mended " + std::to_string(st.mended) + ", latest " + std::to_string(int(st.late_max_us)) + " us; banks from gap to gap (times):"; { std::lock_guard l(bm); char z[64]; std::snprintf(z, sizeof z, " beat %.2f sure %d;", beat.period, beat.hits); t += z; } for (size_t k = 0; k < v.size() && k < 14; k++) t += " " + std::to_string(v[k].second) + " (" + std::to_string(v[k].first) + ")"; note(t); }
        if (st.stalls) pulse = 100;
        if (!stop && !done) { note("the capture stopped (odd trailers " + std::to_string(st.oddtrailers) + ", dropped " + std::to_string(st.drops) + ", skipped " + std::to_string(st.skipped) + ", stalls " + std::to_string(st.stalls) + ", pulses " + std::to_string(st.rx_pulses) + "): " + (st.error.empty() ? std::string("asked for") : st.error)); dead = !st.error.empty() && !st.banks ? dead + 1 : 0; if (dead >= 3) throw std::runtime_error("the program in the adapter stopped answering"); if (!st.error.empty() && ++faults > 25) throw std::runtime_error("the capture keeps stopping"); }
      }
      { std::lock_guard l(cm); pos5 = -1; } if (tx.joinable()) tx.join(); qc.notify_all(); for (auto &t : dec) t.join(); dec.clear();
      try { io.rtw_write8(0x0522, ways[way].close); } catch (...) {} shut(); device = nullptr;
    } catch (const std::exception &e) { err = e.what(); }
    done = true; qc.notify_all(); if (tx.joinable()) tx.join(); for (auto &t : dec) if (t.joinable()) t.join(); dec.clear();
    jaguar2::fw_override_8822b.clear(); Cpu8822b::resident = false;
    if (why.empty()) why = !err.empty() ? err : stop ? "stopped" : ""; status("labdone"); ended = true;
  }
  std::atomic<bool> ended{false};
};
TxLab::TxLab(const TxLabOpts &o, Out u) : p(std::make_unique<Impl>(o, std::move(u))) {}
TxLab::~TxLab() = default;
bool TxLab::running() const { return !p->ended; }
std::vector<uint8_t> TxLab::weak() { std::lock_guard l(p->wm); std::vector<uint8_t> v; if (p->weak.empty()) return v; for (char c : {'T', '4', 'U', 'W'}) v.push_back(uint8_t(c)); for (auto &x : p->weak) v.insert(v.end(), x.begin(), x.end()); return v; }
void TxLab::ask(int s) { s = std::clamp(s, 2, 5); p->askmost = s; if (!p->o.autorate || s < p->askstep) p->askstep = s; }
