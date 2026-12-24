// LOCAL TOOL: sends generated beacons (WiFi centre 5830, lowest power) WHILE capturing with the frame-locked engine. Raw recording only.
// usage: linkrec <packets> <first loop file> <out.u64> psdu.bin...   sends files 0..n-1, then loops the last 32 (from <first loop file>) up to <packets>.
// The capture ring is the upper half of the TX buffer (page 1024 on), so the TX pages are limited to the lower half first.
// No packet limits (removed at the user's request, 2026-12-24) (COUNT file). Env: STEP=n moves the capture phase by one symbol every n shots.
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
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>
#include <libusb.h>
#define private public
#define protected public
#include "jaguar3/RtlJaguar3Device.h"
#undef private
#undef protected
#include "RadiotapBuilder.h"
#include "logger.h"
#include "session.h"
#include "framelock.h"
using namespace wsdr; using clk = std::chrono::steady_clock;
static double ms(clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }
int main(int c, char **v) {
  setvbuf(stdout, nullptr, _IOLBF, 0); if (c < 6) return 2; const int want = atoi(v[1]), loop = atoi(v[2]), nf = c - 4; const std::string out = v[3];
  const char *cf = getenv("COUNT"); int sent = -1; if (cf) { std::ifstream f(cf); f >> sent; }
  if (want < 1 || loop < 0 || loop + 32 > nf || sent < 0 || false) { printf("refused: want %d loop %d files %d sent %d\n", want, loop, nf, sent); return 3; }
  std::vector<std::vector<uint8_t>> P; for (int i = 0; i < nf; i++) { auto p = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/40/SGI"), true); std::ifstream f(v[4 + i], std::ios::binary); std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
    if (b.size() != 17817) { printf("%s: wrong size\n", v[4 + i]); return 5; } b.resize(b.size() - 4); p.insert(p.end(), b.begin(), b.end()); P.push_back(p); }
  OpenOpts o; o.pid = kPid8812eu; o.channel = 164; o.bw = 40; o.offset = 1; o.thermal_track = false; Session s(std::make_shared<Logger>());
  try { s.open(o); } catch (const std::exception &e) { printf("open failed: %s\n", e.what()); return 1; }
  auto *d = dynamic_cast<RtlJaguar3Device *>(s.radio()); if (!d) { puts("not jaguar3"); return 1; } auto &io = d->_device;
  d->SetTxPower(0); if (d->GetTxPowerState().ofdm_index > 0) { puts("power is not at the lowest index, stopping"); return 4; }
  s.reg().set_cap(4);
  { // TX pages 0..1007 only; same register order as HalmacJaguar3MacInit::priority_queue_cfg
    const uint16_t bd = 1008, pub = bd - 64 * 3 - 1; io.rtw_write16(0x0240, pub); io.rtw_write32(0x022C, io.rtw_read32(0x022C) | 1u << 31); io.rtw_write16(0x0204, bd); io.rtw_write16(0x0424, bd); io.rtw_write16(0x0206, bd); io.rtw_write16(0x0456, bd);
    io.rtw_write8(0x0208, io.rtw_read8(0x0208) | 1); int n = 1000; while ((io.rtw_read8(0x0208) & 1) && --n) {} printf("TX pages limited to %u: list init %s, free page words %08x %08x %08x %08x\n", bd, n ? "ok" : "TIMEOUT", io.rtw_read32(0x230), io.rtw_read32(0x234), io.rtw_read32(0x238), io.rtw_read32(0x240)); if (!n) return 7; }
  for (uint32_t a : {0x500u, 0x504u, 0x508u, 0x50cu}) { uint32_t q = io.rtw_read32(a); io.rtw_write32(a, q & 0xffff00ffu); }
  std::atomic<bool> go{false}, over{false}, cap_dead{false}; std::vector<double> late; int ok = 0, tried = 0; double took = 0; clk::time_point t0; const uint32_t txdma0 = io.rtw_read32(0x0210);
  std::thread tx([&] { while (!go && !cap_dead) std::this_thread::sleep_for(std::chrono::milliseconds(1)); if (cap_dead) { over = true; return; }
    { std::ofstream f(cf); f << sent + want; } printf("SENDING %d packets, total after this run %d \n", want, sent + want); t0 = clk::now() + std::chrono::milliseconds(20); int bad = 0;
    for (int i = 0; i < want && !cap_dead; i++) { const auto due = t0 + std::chrono::nanoseconds(int64_t(i * 7163080.)); if (due > clk::now() + std::chrono::microseconds(400)) std::this_thread::sleep_until(due - std::chrono::microseconds(300)); while (clk::now() < due) {}
      const auto a = clk::now(); const auto &p = P[i < nf ? i : loop + (i - loop) % 32]; const bool g = d->send_packet(p.data(), p.size()); tried++; ok += g; bad = g ? 0 : bad + 1; late.push_back(ms(due, a) * 1e3); if (bad > 20) { puts("20 sends failed in a row, stopping"); break; } }
    took = ms(t0, clk::now()) / 1e3; over = true; });
  FILE *f = fopen(out.c_str(), "wb"), *fl = fopen((out + ".shots").c_str(), "w"); std::mutex m; std::condition_variable cv; std::deque<std::shared_ptr<avrx::Shot>> q; bool end = false; size_t ns = 0;
  std::thread wr([&] { std::unique_lock l(m); for (;;) { cv.wait(l, [&] { return end || !q.empty(); }); if (q.empty()) return; auto x = q.front(); q.pop_front(); l.unlock(); fwrite(x->w.data(), 8, x->w.size(), f); l.lock(); } });
  const int step = getenv("STEP") ? atoi(getenv("STEP")) : 0; uint8_t tag = 1; int tail = 0;
  const std::string err = avrx::FrameLock(s, getenv("IGI") ? atoi(getenv("IGI")) : 0x3c, 18514, 35816 - 18514).run([&](avrx::Shot &&x) { const double t = ms(t0, clk::now()); if (ns == 20) go = true;
      fprintf(fl, "%zu arm %u par %d skip %u end %.0f corr %08x host_ms %.2f\n", ns, x.arm5, x.parity, x.skipped, x.end_us, x.corr, go ? t : -1.); ns++; { std::lock_guard l(m); q.push_back(std::make_shared<avrx::Shot>(std::move(x))); } cv.notify_one(); return !(over && ++tail > 60); },
    [&]() -> uint32_t { if (!step || ns % step) return 0; if (++tag == 0) tag = 1; return uint32_t(tag) << 24 | 514u; });
  cap_dead = true; tx.join(); { std::lock_guard l(m); end = true; } cv.notify_one(); wr.join(); fclose(f); fclose(fl);
  printf("CAPTURE: %zu shots, error '%s'\n", ns, err.c_str()); if (late.empty()) { puts("nothing was sent"); { std::ofstream g(cf); g << sent; } return 6; } { std::ofstream g(cf); g << sent + tried; }
  printf("TXDMA status before %08x after %08x, free page words %08x %08x %08x %08x\n", txdma0, io.rtw_read32(0x0210), io.rtw_read32(0x230), io.rtw_read32(0x234), io.rtw_read32(0x238), io.rtw_read32(0x240));
  std::sort(late.begin(), late.end()); printf("accepted %d of %d; late us median %.0f 99%% %.0f max %.0f; sending took %.2f s\nEND\n", ok, tried, late[late.size() / 2], late[late.size() * 99 / 100], late.back(), took); return 0; }
