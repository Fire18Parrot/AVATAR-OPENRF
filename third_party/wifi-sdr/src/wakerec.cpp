// LOCAL TOOL: sends a generated beacon run (RTL8812EU, WiFi centre 5830 MHz, lowest power), then at once records with the bulk capture path.
// usage: wakerec <packets 0..1396> <shots> <out.u64> psdu.bin...     packets 0 = receive only, nothing is sent.
// No packet limits (removed at the user's request, 2026-12-24) (beacon_tx/bind/sent.count, given in COUNT). Env: RATE (2 = 20 MS/s, 1 = 40), IGI (60), TUNE=1: afterwards also tune to 5840 / 20 MHz and record there.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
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
#include <iostream>
#include <array>
#include <atomic>
#include <libusb.h>
#define private public
#define protected public
#include "jaguar3/RtlJaguar3Device.h"
#undef private
#undef protected
#include "RadiotapBuilder.h"
#include "logger.h"
#include "session.h"
#include "stream_wake.h"
using namespace wsdr; using clk = std::chrono::steady_clock;
static double ms(clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }
int main(int c, char **v) {
  setvbuf(stdout, nullptr, _IOLBF, 0); if (c < 4) return 2; const int want = atoi(v[1]); const unsigned shots = atoi(v[2]); std::string out = v[3];
  const char *cf = getenv("COUNT"); int sent = -1; if (cf) { std::ifstream f(cf); f >> sent; }
  if (want < 0 || want > c - 4 || (want && (sent < 0 || false))) { printf("refused: want %d, files %d, sent so far %d\n", want, c - 4, sent); return 3; }
  std::vector<std::vector<uint8_t>> P; for (int i = 0; i < want; i++) { auto p = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/40/SGI"), true); std::ifstream f(v[4 + i], std::ios::binary); std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
    if (b.size() != 17817) { printf("%s: wrong size\n", v[4 + i]); return 5; } b.resize(b.size() - 4); p.insert(p.end(), b.begin(), b.end()); P.push_back(p); }
  OpenOpts o; o.pid = kPid8812eu; o.channel = 164; o.bw = 40; o.offset = 1; o.thermal_track = false; Session s(std::make_shared<Logger>());
  try { s.open(o); } catch (const std::exception &e) { printf("open failed: %s\n", e.what()); return 1; }
  auto *d = dynamic_cast<RtlJaguar3Device *>(s.radio()); if (!d) { puts("not jaguar3"); return 1; } auto &io = d->_device;
  d->SetTxPower(0); auto ps = d->GetTxPowerState(); if (ps.ofdm_index > 0) { puts("power is not at the lowest index, stopping"); return 4; }
  s.reg().set_cap(4);
  auto rec = [&](const char *tag, unsigned n, int rate, const std::string &fn, std::function<void()> hook = {}) { auto a = clk::now(); std::vector<uint8_t> buf; buf.reserve(size_t(n) * 0x40000); size_t k = 0; double first = 0; StreamStats st; std::vector<double> at;
    try { StreamCfg q; q.la.rate_sel = rate; q.la.igi = getenv("IGI") ? atoi(getenv("IGI")) : 0x3c; q.la.no_cca = true; q.gapped = q.gapped2 = q.gapped3 = q.la.full = true; q.guard_us = -2; q.depth = 128; StreamWake str(s, q); str.hook = [&] { if (hook) hook(); a = clk::now(); };
      st = str.run([&](const uint8_t *b, const BankInfo &bi) { if (!k) first = ms(a, clk::now()); if (k % 4 == 3) at.push_back(ms(a, clk::now())); buf.insert(buf.end(), b, b + 0x10000); return ++k < size_t(n) * 4; }); } catch (const std::exception &e) { st.error = e.what(); }
    for (size_t i = 0; i + 0x40000 <= buf.size(); i += 0x40000) std::rotate(buf.begin() + i, buf.begin() + i + 0x20000, buf.begin() + i + 0x40000);
    std::ofstream(fn, std::ios::binary).write((char *)buf.data(), buf.size() / 0x40000 * 0x40000);
    printf("REC %s: %zu shots at %.0f MS/s, first after %.0f ms, last after %.0f ms, stale %u strays %u error '%s' -> %s\n", tag, k / 4, 80. / (1 << rate), first, at.empty() ? 0 : at.back(), st.stale, st.strays, st.error.c_str(), fn.c_str()); };
  const int rate = getenv("RATE") ? atoi(getenv("RATE")) : 2; puts("READY");
  std::vector<double> late; int ok = 0; double took = 0;
  auto send = [&] { for (uint32_t a : {0x500u, 0x504u, 0x508u, 0x50cu}) { uint32_t q = io.rtw_read32(a); io.rtw_write32(a, q & 0xffff00ffu); }   // no random back-off
    { std::ofstream f(cf); f << sent + want; } printf("SENDING %d packets, total after this run %d \n", want, sent + want); int bad = 0; auto t0 = clk::now() + std::chrono::milliseconds(20);
    for (int i = 0; i < want; i++) { auto due = t0 + std::chrono::nanoseconds(int64_t(i * 7163080.)); if (due > clk::now() + std::chrono::microseconds(400)) std::this_thread::sleep_until(due - std::chrono::microseconds(300)); while (clk::now() < due) {}
      auto a = clk::now(); bool g = d->send_packet(P[i].data(), P[i].size()); ok += g; bad = g ? 0 : bad + 1; late.push_back(ms(due, a) * 1e3); if (bad > 20) { puts("20 sends failed in a row, stopping"); break; } }
    took = ms(t0, clk::now()) / 1e3; std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (const char *h = getenv("HOP")) { auto b = clk::now(); d->FastRetune(uint8_t(atoi(h)), false); printf("hop to primary %s took %.1f ms\n", h, ms(b, clk::now())); } };   // receive-only retune after the last packet
  if (want) { rec("after", shots, rate, out, send); printf("late >1 ms (packet:us):"); for (size_t i = 0; i < late.size(); i++) if (late[i] > 1000) printf(" %zu:%.0f", i, late[i]); puts(""); if (late.empty()) { puts("nothing was sent"); return 6; } std::sort(late.begin(), late.end());
    printf("accepted %d of %zu; late us median %.0f 99%% %.0f max %.0f; sending took %.2f s\n", ok, late.size(), late[late.size() / 2], late[late.size() * 99 / 100], late.back(), took);
  } else rec("quiet", shots, rate, out);
  if (getenv("TUNE")) { auto a = clk::now(); s.tune(168, 20); printf("retune to 5840 took %.0f ms\n", ms(a, clk::now())); rec("tuned", 10, 2, out + ".tuned"); }
  puts("END"); return 0; }
