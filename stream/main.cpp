// SPDX-License-Identifier: GPL-2.0-only
// avatar-stream-tx: shows pictures on your own Walksnail Avatar goggles with an RTL8812EU, which takes the place of your own VTX (switched off). SENDS on 5839 MHz.
// avatar-stream-tx -v VTX_ID -g GOGGLES_ID [-t SECONDS] [-p POWER] [-b] ASSETS < raw I420 pictures, 1280x720      (IDs: 8 hex digits; POWER 0 = lowest)
// Settings from the environment: FPS (30), KBIT (1450), TEMP_C (VTX temperature the goggles show, below 300), ENC (encoder threads).
#include <exception>
#include <csignal>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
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
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>
#include <sys/resource.h>
#include <unistd.h>
#include <libusb.h>
#define private public
#define protected public
#include "jaguar3/RtlJaguar3Device.h"
#undef private
#undef protected
#include "session.h"
#include "RadiotapBuilder.h"
#include "framelock_slot.h"
#include "bdec.h"
#include "logger.h"
#include "video.h"
// 64980: see fastpkt.h. 35815.275: the frame in fifths of a us as measured on a VTX [M].
static size_t NB = 64980; constexpr double P5 = 35815.275;
using Pk = std::vector<uint8_t>;
static volatile sig_atomic_t gQuit = 0, gBind = 0;   // SIGINT, SIGTERM: stop; SIGUSR1: bind mode, SIGUSR2: back to normal
int main(int argc, char **argv) {
  std::set_terminate([] {   // say why instead of just aborting; the threads need no clean end
    std::string w = "unknown error"; if (auto p = std::current_exception()) try { std::rethrow_exception(p); } catch (const std::exception &x) { w = x.what(); } catch (...) {}
    if (w.find("busy") != std::string::npos) w = "The adapter is in use by another program."; std::printf("%s\n", w.c_str()); std::fflush(stdout); std::_Exit(3);
  });
  uint32_t me = 0, gid = 0; double seconds = 1e9; int power = 0; std::string assets; bool bind = false; for (int i = 1; i < argc; i++) { const std::string a = argv[i]; const char *n = i + 1 < argc ? argv[i + 1] : ""; if (a == "-b") bind = true; else if (a == "-v") me = uint32_t(strtoul(n, nullptr, 16)), i++; else if (a == "-g") gid = uint32_t(strtoul(n, nullptr, 16)), i++; else if (a == "-t") seconds = atof(n), i++; else if (a == "-p") power = atoi(n), i++; else assets = a; }
  if (!me || !gid || assets.empty()) { std::puts("avatar-stream-tx -v VTX_ID -g GOGGLES_ID [-t SECONDS] [-p POWER] [-b] ASSETS < raw I420 1280x720"); return 2; }
  // 5815, 80 MHz wide: the burst lies 24 MHz above the middle, where no pilot and no centre leak disturbs it. + 2.5: the goggles' beacon against the
  // video [M].
  // The beacon is outside the 20 MHz that are recorded, so it is looked for where it folds to.
  const char *mode = "VHT1SS_MCS3/80/SGI"; const int mhz = 5815, ch = 5839; const double alias = std::remainder((ch + 2.5 - mhz) * 1e6, 20e6); const bool calib = false, listen = false;   // the tables fit this one channel
  auto live = std::make_unique<Live>(assets, "-", gid, me); live->idle = true; std::vector<Pk> K[5]; { const auto h = devourer::build_stream_radiotap(devourer::parse_tx_mode_str(mode), true); for (int pair : {0, 1}) for (int two : {0, 1}) for (auto &a : live->answers(two, pair)) { Pk p(h.begin(), h.end()); p.insert(p.end(), a.begin(), a.end()); K[pair ? (two ? 3 : 4) : two ? 0 : 1].push_back(std::move(p)); }   /* K[0]: two-antenna layout */ }
  auto t0 = std::chrono::steady_clock::now(); auto now = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  // - 6: the number of the first of four 20 MHz channels.
  auto lg = std::make_shared<Logger>(); lg->set_level(Logger::Level::Warn); wsdr::OpenOpts o; o.pid = wsdr::kPid8812eu; o.bw = 80; o.channel = (mhz - 5000) / 5 - 6; o.offset = 1; o.thermal_track = false; wsdr::Session s(lg); s.open(o);
  // Lowest power first; more only when asked for.
  auto *dev = dynamic_cast<RtlJaguar3Device *>(s.radio()); auto &io = dev->_device; dev->SetTxPower(0); if (power > 0) dev->SetTxPower(uint8_t(power)); std::printf("chip %s power %d\n", s.chip().c_str(), int(dev->GetTxPowerState().ofdm_index));
  std::printf("pages: boundary %u public %u queues %u %u %u %u\n", io.rtw_read16(0x0204), io.rtw_read16(0x0240), io.rtw_read16(0x0230), io.rtw_read16(0x0234), io.rtw_read16(0x0238), io.rtw_read16(0x023C));
  {
  // [M] the capture ring lies in the memory for sent packets from page 1024 on, so the queues must end before it. Here all pages go to one pool: a
  // packet
  // needs more than 500 of them.
  const uint16_t bd = 1008, pub = bd - 1; for (uint16_t q : {0x0230, 0x0234, 0x0238, 0x023C}) io.rtw_write16(q, 0); io.rtw_write16(0x0240, pub); io.rtw_write32(0x022C, io.rtw_read32(0x022C) | 1u << 31); io.rtw_write16(0x0204, bd); io.rtw_write16(0x0424, bd); io.rtw_write16(0x0206, bd); io.rtw_write16(0x0456, bd); io.rtw_write8(0x0208, io.rtw_read8(0x0208) | 1); int k = 1000; while ((io.rtw_read8(0x0208) & 1) && --k) {}
  }
  // The window for the random waiting time to 0, in all four queues [802.11 calls it CW].
  for (uint32_t a : {0x500u, 0x504u, 0x508u, 0x50cu}) { const uint32_t x = io.rtw_read32(a); io.rtw_write32(a, x & 0xffff00ffu); }
  // [M] 7.05 % of the bursts were lost whole with it on, none with it off.
  if (!getenv("BCN")) io.rtw_write8(0x0550, uint8_t((io.rtw_read8(0x0550) & ~0x08) | 0x10));   // the chip's own WiFi beacon timer off: every 102.4 ms it held one burst back
  s.reg().set_cap(4);
  enum { Quiet, Any, Restart, Named, Video }; static const char *const nm[] = {"silent", "answers, naming nobody", "restarting (silent)", "answers, naming the goggles", "VIDEO"}; std::atomic<int> st{calib ? Video : Quiet}; double since = 0, heard = -9; uint32_t goggles = 0, asked = 0; bool paired = !bind; goggles = gid;   // the goggles know this VTX already: answer their search, no bind
  std::atomic<bool> stop{false}, lock{calib}; std::atomic<int> antmode{3}; std::atomic<uint32_t> corr{0}; uint32_t tag = 1; std::mutex m; std::condition_variable cv; std::deque<avrx::Shot> q; std::atomic<long> slotno{0}; std::atomic<int> ok{0}, bad{0}, late{0};
  auto say = [&](int n) { if (n != st) { std::printf("%8.3f s  %s\n", now(), nm[n]); std::fflush(stdout); st = n; since = now(); } };
  auto steer = [&](double us) { const int32_t f = int32_t(std::lround(us * 5)); corr = (++tag & 255) << 24 | (uint32_t(f) & 0xffffff); };
  std::vector<std::vector<uint64_t>> kept; const int keep = getenv("KEEP") ? atoi(getenv("KEEP")) : 400; int lines = 0, saved = 0, shots = 0, seen = 0, good = 0; double lastat = 0; std::vector<double> errs;
  // Where the beacon should begin in the capture: symbol 2 needs to be whole and the end must be inside
  // -165 us: see EarAim in native/avatar/ear.h.
  constexpr double kAim = -165;
  std::atomic<long> handn{0}; std::atomic<int> handi{-1};
  std::thread dec([&] { BeaconDec d; int hold = 0, miss = 0, stray = 0; std::vector<double> acc; double drift = 0; int sinceadj = 0; for (;;) { avrx::Shot x; { std::unique_lock l(m); cv.wait(l, [&] { return stop || !q.empty(); }); if (stop) return; x = std::move(q.front()); q.pop_front(); }
      // 1.7 s [G]: the goggles are silent while they start again after binding.
      if (calib) continue; const double t = now(); if (const int w = gBind) { gBind = 0; paired = w != 1; asked = 0; std::printf("%8.3f s    bind mode %s\n", t, paired ? "off" : "on"); std::fflush(stdout); say(Quiet); } live->idle = st != Video; if (st == Restart && t - since > 1.7) say(Quiet);
      std::vector<std::complex<float>> a(16320), a2(16320); auto s12 = [](uint64_t u) { const int k = int(u & 0xfff); return float(k > 2047 ? k - 4096 : k); }; for (int i = 0; i < 16320; i++) a[i] = {s12(x.w[i + 1]), s12(x.w[i + 1] >> 12)}, a2[i] = {s12(x.w[i + 1] >> 44), s12(x.w[i + 1] >> 32)};
      const auto g = d.read(a, alias, &a2); static FILE *tr = getenv("TRACE") ? std::fopen(getenv("TRACE"), "w") : nullptr; if (tr) std::fprintf(tr, "%d %.3f %d %d %d %.1f %.0f %.2f %d %d %d\n", int(x.n), t, int(st), int(lock), int(g.found), g.at / 20, g.cfo, g.score, g.wrong, int(g.ok), hold); if (hold > 0) { hold--; if (!lock) continue; }
      if (g.found) { seen++; const double at = g.at / 20 - kAim; miss = 0; sinceadj++;
        // 20 and 60 us, 25 times [G]: beacons far off may be another pair's; only when they stay do we follow.
        if (lock && std::abs(at) > 20 && ++stray < 25) {} else if (!lock || std::abs(at) > 60) { stray = 0; if (hold > 0) continue; steer(at); lock = std::abs(at) < 60; hold = 4; acc.clear(); }
        // Middle of eight, and nothing under .3 us: the chip's clock steps in fifths. [M] rms .9 us in the end.
        else { stray = 0; acc.push_back(at); errs.push_back(at); if (acc.size() >= 8 && hold <= 0) { auto b = acc; std::nth_element(b.begin(), b.begin() + 4, b.end()); if (std::abs(b[4]) > .3) { steer(b[4]); hold = 4; } acc.clear(); } } }
      // 430: see EarAim.
      else if (++miss > 400 || (!lock && hold <= 0)) { lock = false; steer(430); hold = 3; if (miss > 400) miss = 0; }
      // 22 .. 33: see beacon_ids() in native/avatar/ear.h.
      const bool real = g.ok && g.m[2] >= 22 && g.m[2] <= 33; static FILE *raw = getenv("RAW") ? std::fopen(getenv("RAW"), "w") : nullptr; if (raw && g.ok) { std::fprintf(raw, "%.4f %d %.1f ", t, int(st), g.cfo); for (int i = 0; i < 36; i++) std::fprintf(raw, "%02x", g.m[i]); std::fprintf(raw, " %ld %ld %d\n", long(x.n), long(handn), int(handi)); } if (st == Video && g.found && g.score > .5f) heard = t; if (!real) { if (t - heard > 2.0 && st != Quiet && st != Restart) say(Quiet); continue; } good++;
      // Byte 15 [G, right in 8 of 8 links]: 06 = these goggles have not met a VTX since power-on, 03 = they have. The first kind reads only the layout
      // for two
      // antennas.
      const auto &b = g.m; if (antmode != b[15]) { std::printf("%8.3f s    antenna mode %d\n", t, int(b[15])); antmode = b[15]; } auto id = [&](int k) { return uint32_t(b[k]) << 24 | uint32_t(b[k + 1]) << 16 | uint32_t(b[k + 2]) << 8 | b[k + 3]; }; const uint32_t gg = id(17), vv = id(21); const bool conn = (b[3] >> 6) == 3, pair = b[4] & 1; heard = t; { static double asked4 = -9; if (st == Video && (b[0] & 7) && !live->expected(long(live->nburst) - 1, b[0] & 7) && t - asked4 > .3) { asked4 = t; live->wantkey = true; } }   // a block was lost: start again with a whole picture
     
      static std::string lk; char h[200]; std::snprintf(h, sizeof h, "%s state %d%s, countdown %d, copies %s, rate %d, channel %d%s, goggles %08x calls %08x, %02x%02x%02x%02x el %02x len %d", g.second ? "2nd format" : "1st format", b[3] >> 6, pair ? " PAIRING" : "", b[5] >> 4, (b[6] & 7) == 2 ? "4" : (b[6] & 7) == 1 ? "2" : "?", b[7] & 7, 4900 + (b[8] | (b[9] & 3) << 8), b[7] >> 3 ? " CHANNEL CHANGE" : "", gg, vv, b[13], b[14], b[15], b[16], b[2] > 22 ? b[25] : 0, b[2]);
      if (lk != h) { lk = h; if (++lines < 400) { std::printf("%8.3f s    beacon: %s\n", t, h); std::fflush(stdout); } }
      if (st == Restart) continue;
      if (!paired) { if (pair && !conn && gg == gid && (vv == 0xffffffffu || vv == me)) {   /* only the goggles given with -g */ asked = gg; if (!listen && st != Any) say(Any); } else if (listen) {} else if ((pair && conn && vv == me) || (st == Any && !pair && gg == asked)) { goggles = gg; paired = true; std::printf("%8.3f s    PAIRED with goggles %08x\n", t, gg); std::fflush(stdout); say(Restart); } }
      else if (gg == goggles && (vv == me || vv == 0xffffffffu)) { if (!conn) { if (st != Named) say(Named); } else if (vv == me && !pair && !(b[5] >> 4) && st != Video) say(Video); } } });
  // Sender: one packet handed over for every slot, just after the previous slot
  // 150 us: short against the 1.6 ms the gate is open.
  std::thread tx([&] { setpriority(PRIO_PROCESS, 0, -10); long last = -1; size_t i[5] = {}; int was = -1; while (!stop) { const long n = slotno; if (n == last) { std::this_thread::sleep_for(std::chrono::microseconds(150)); continue; } if (last >= 0 && n > last + 1) late++; last = n; static const bool force = getenv("FORCE"); const int z = force ? int(Any) : int(st); if (!lock || z == Quiet || z == Restart) { was = z; continue; } const int k = z == Any ? (antmode == 6 ? 3 : 4) : z == Named ? (antmode == 6 ? 0 : 1) : 2;   /* the goggles listen for two antennas (6) after power-on, for one (3) once a VTX has said it has one */ if (z != was) { was = z; i[k] = size_t(n); }
      static Pk lp; static const size_t nloop = getenv("LOOP") ? size_t(atol(getenv("LOOP"))) : 0; static std::vector<Pk> lv; static size_t li = 0; int at = -1;   // LOOP=N (for tests): the first N video packets again and again, LOOPOUT keeps them
      if (k == 2 && nloop && lv.size() == nloop) { at = int(li++ % nloop); lp = lv[size_t(at)]; }
      else if (k == 2) { std::vector<uint8_t> f; if (!live->take(f)) continue; at = int(long(live->nburst) - 1); static const Pk head = [&] { auto h = devourer::build_stream_radiotap(devourer::parse_tx_mode_str(mode), true); return Pk(h.begin(), h.end()); }(); lp = head; lp.insert(lp.end(), f.begin(), f.end()); if (nloop) { lv.push_back(lp); if (lv.size() == nloop && getenv("LOOPOUT")) { std::ofstream o(getenv("LOOPOUT"), std::ios::binary); for (auto &q : lv) o.write((const char *)q.data() + head.size(), long(q.size() - head.size())); std::printf("loop kept\n"); std::fflush(stdout); } } static int cnt = 0; if (++cnt % 279 == 0) { std::printf("%8.3f s  live: %ld pictures, %ld dropped, %ld bursts, %ld not ready in time, encoder %.1f ms, packet %.1f ms\n", now(), long(live->npic), long(live->dropped), long(live->nburst), long(live->under), double(live->encms), double(live->pktms)); std::fflush(stdout); } }
      const Pk &p = k == 2 ? lp : K[k][size_t(n - long(i[k])) % K[k].size()]; handn = n; handi = k == 2 ? at : int(size_t(n - long(i[k])) % K[k].size()); dev->send_packet(p.data(), p.size()) ? ok++ : bad++; if (bad > 60) stop = true; } });
  // 64: receive gain, enough for goggles on the same table [G]. 5190 [M]: puts the burst 351 us after the end of the beacon; a real pair has 350.6.
  std::string e; { const int igi = getenv("GAIN") ? atoi(getenv("GAIN")) : 64; avrx::FrameLock fl(s, igi, std::vector<uint32_t>{35815}); fl.tx_period5 = 35815; fl.slot5 = getenv("SLOT") ? uint32_t(atoi(getenv("SLOT"))) : 5190; std::signal(SIGINT, [](int) { gQuit = 1; }); std::signal(SIGTERM, [](int) { gQuit = 1; }); std::signal(SIGUSR1, [](int) { gBind = 1; }); std::signal(SIGUSR2, [](int) { gBind = 2; }); std::puts("READY"); std::fflush(stdout); t0 = std::chrono::steady_clock::now(); FILE *o = getenv("OUT") ? std::fopen(getenv("OUT"), "wb") : nullptr;
    // At most 4 waiting: older captures would only make the timing lag behind.
    e = fl.run([&](avrx::Shot &&x) { slotno++; shots++; if (o && lock && int(kept.size()) < keep) kept.push_back(x.w); { std::lock_guard l(m); if (q.size() < 4) q.push_back(std::move(x)); } cv.notify_one(); return !stop && !gQuit && now() < seconds; }, [&] { return corr.exchange(0); }); for (auto &w : kept) if (o) std::fwrite(w.data(), 8, 16384, o); if (o) std::fclose(o); }
  { std::lock_guard l(m); stop = true; } cv.notify_all(); std::puts("closing"); std::fflush(stdout); dec.join(); tx.join(); double q2 = 0; for (double x : errs) q2 += x * x; std::printf("END captures %d, beacons seen %d, read %d, sent %d, failed %d, slots skipped %d, timing error rms %.2f us %s\n", shots, seen, good, int(ok), int(bad), int(late), errs.empty() ? 0. : std::sqrt(q2 / errs.size()), e.c_str()); return 0; }
