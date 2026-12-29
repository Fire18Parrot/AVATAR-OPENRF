// SPDX-License-Identifier: GPL-2.0-only
// By timaa66 with changes. Labels: [M] measured, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX; measurements in docs/RTL8812BU.md). What
// has
// no label was chosen by the author without a comparison written down.
#include "t4u.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include "osd.h"
#include "txlab.h"
#include "usbmode.h"
namespace {
int64_t nowms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::string hex8(uint32_t v) { char b[9]; std::snprintf(b, sizeof b, "%08x", v); return b; }
std::string esc(const std::string &s) { std::string r; for (char c : s) if (c == '"' || c == '\\') { r += '\\'; r += c; } else r += uint8_t(c) < 32 ? ' ' : c; return r; }
// Our own JSON, flat but for one array: the value behind a key, as text.
// No JSON library: this text is made by txlab.cpp, never by anybody else.
std::string val(const std::string &j, const char *key) { const std::string k = std::string("\"") + key + "\":"; const size_t a = j.find(k); if (a == std::string::npos) return {}; size_t b = a + k.size(); if (j[b] == '"') { const size_t e = j.find('"', b + 1); return j.substr(b + 1, e - b - 1); } const size_t e = j.find_first_of(",}", b); return j.substr(b, e - b); }
double num(const std::string &j, const char *key) { return std::atof(val(j, key).c_str()); }
std::mutex lgm; std::deque<std::string> lines;                // the log
// 1500 lines [G]: several minutes, and small enough to copy from the phone.
void keep(const std::string &s) { std::time_t t = std::time(nullptr); std::tm q{}; localtime_r(&t, &q); char b[16]; std::strftime(b, sizeof b, "%H:%M:%S ", &q); std::lock_guard l(lgm); lines.push_back(b + s); if (lines.size() > 1500) lines.pop_front(); }
std::atomic<bool> more{false}; std::atomic<int> power{0};   // power: quarter dB above index 12
// 12: the lowest power step we send with [G]; half a dB each.
constexpr int kLow = 12;
struct Run {
  t4u_out out{}; int channel = 5878; uint32_t goggles = 0, vtx = 0; bool listen = false; int64_t t0 = nowms();
  std::mutex m; std::string state = "starting", error, live, heardg, heardv; int64_t telat = 0; std::string tel; int threads = 0, idx = kLow, top = kLow, losses = 0, worst = 0; bool linked = false; int64_t since = 0, lostat = 0, longest = 0; // under m; losses: of the link, worst: ms from air to picture, longest: ms without a link
  avrx::Osd osd; std::vector<uint8_t> sets; std::unique_ptr<TxLab> lab; std::mutex labm; /* lab, once the supervisor runs */ // sets: the video's thread (under TxLab's lock)
  // Up to 6 times [G]: after that something is broken that a restart does not mend.
  TxLabOpts opts; TxLab::Out up; std::thread again; std::condition_variable cv; bool end = false, wanted = false; int restarts = 0; int64_t livelog = 0; // the program in the chip can stop: load it anew, up to 6 times
  void supervise() { for (std::unique_lock l(m);;) { cv.wait(l, [&] { return end || wanted; }); if (end) return; wanted = false; l.unlock(); { std::lock_guard q(labm); lab.reset(); } l.lock(); if (cv.wait_for(l, std::chrono::milliseconds(700), [&] { return end; })) return; l.unlock(); say("starting the adapter again"); { std::lock_guard q(labm); lab = std::make_unique<TxLab>(opts, up); if (more) lab->ask(3); } l.lock(); } }
  ~Run() { { std::lock_guard l(m); end = true; } cv.notify_all(); if (again.joinable()) again.join(); lab.reset(); }
  void say(const std::string &s) { keep(s); if (out.log) out.log(s.c_str()); }
  void json(const std::string &j) {
    const std::string ev = val(j, "ev"); std::string line = j;
    { std::lock_guard l(m);
      if (ev == "live") { const bool k = val(j, "link") == "true" && num(j, "pics") > 0; if (k && !since) since = nowms(); if (since && linked && !k) { losses++; lostat = nowms() - 1000; /* it counts as lost after a second without a block */ keep("LINK LOST"); } if (k && !linked && lostat) { longest = std::max(longest, nowms() - lostat); keep("link back after about " + std::to_string((nowms() - lostat + 500) / 1000) + " s"); lostat = 0; } linked = k; if (since && nowms() - since > 5000) worst = std::max(worst, int(num(j, "air_max")));
        // 9800 ms: a status line comes every second, one in ten is kept in the log.
        if (nowms() - livelog < 9800) line.clear(); else livelog = nowms(); live = j; if (const std::string t = val(j, "tel"); !t.empty() && val(j, "link") == "true") { tel = t; telat = nowms(); } if (state == "starting" || state == "checking") state = "linking"; }
      // IDs stay out of everything a user may copy and publish.
      else if (ev == "ids") { heardg = val(j, "goggles"); heardv = val(j, "vtx"); line = "{\"ev\":\"ids\"}"; } // IDs stay out of the log
      else if (ev == "labreply" || ev == "labstatus") line.clear();
      else if (ev == "power") { idx = int(num(j, "index")); top = int(num(j, "max")); }
      else if (ev == "vtx") line = "{\"ev\":\"vtx\",\"note\":\"another VTX of these goggles answered\"}";
      else if (ev == "lab") { const std::string n = val(j, "note"); if (n.find("decoders on") != std::string::npos) { threads = std::atoi(n.c_str()); state = listen ? "listening" : "checking"; } }
      else if (ev == "labdone") { const std::string w = val(j, "why"); if ((w.find("stopped answering") != std::string::npos || w.rfind("rtw_", 0) == 0) && !end && restarts < 6) { restarts++; wanted = true; state = "starting"; cv.notify_all(); } else if (w != "stopped" && w != "IDs read") { state = "error"; error = w.empty() ? "the receiver stopped" : w; } else if (!listen) state = "stopped"; } }
    if (!line.empty()) say(line);
  }
  // One picture in Annex B: the parameter sets go ahead by themselves when they are new, as the app's decoder wants them.
  void picture(const uint8_t *d, size_t n) {
    // Types from H.265: below 32 a picture, 16 to 21 a key picture, 32 to 34 parameter sets.
    size_t vcl = n; bool key = false; for (size_t i = 0; i + 4 < n; i++) if (!d[i] && !d[i + 1] && d[i + 2] == 1) { const int t = d[i + 3] >> 1 & 63; if (t < 32) { vcl = i && !d[i - 1] ? i - 1 : i; key = t >= 16 && t <= 21; break; } i += 2; }
    std::vector<uint8_t> s; for (size_t i = 0; i + 4 < vcl;) { if (d[i] || d[i + 1] || d[i + 2] != 1) { i++; continue; } size_t e = i + 3; while (e < vcl && !(e + 2 < vcl && !d[e] && !d[e + 1] && d[e + 2] <= 1)) e++; const int t = d[i + 3] >> 1 & 63; if (t >= 32 && t <= 34) { s.push_back(0); s.insert(s.end(), d + i, d + e); } i = e; }
    if (!s.empty() && s != sets) { sets = s; if (out.picture) out.picture(sets.data(), sets.size(), 0, 1); }
    if (out.picture && !sets.empty()) out.picture(d, n, key, 0);
  }
};
std::mutex gm; std::unique_ptr<Run> g;   // gm: starts and stops
std::vector<uint8_t> lastweak;                              // under gm
// Always gm before sm; status and OSD are asked for from the app's drawing thread, which must not wait for a start or stop.
std::mutex sm;                                              // status and OSD against the end of a run
}
int t4u_start(int fd, int channel, uint32_t goggles, uint32_t vtx, int listen, t4u_out out) {
  std::lock_guard l(gm); { std::unique_ptr<Run> old; { std::lock_guard s(sm); old = std::move(g); } }
  auto r = std::make_unique<Run>(); r->out = out; r->channel = channel; r->goggles = goggles; r->vtx = vtx; r->listen = listen; Run *p = r.get(); std::string err;
  // [M] 5878 MHz is the only channel that was tried with this adapter.
  if (channel != 5878) err = "with this adapter only 5878 MHz works so far. Set the goggles and the VTX to that channel";
  else if (!listen && (!goggles || !vtx || goggles == 0xffffffffu || vtx == 0xffffffffu)) err = "no VTX chosen";
  else if (fd >= 0) {
    std::string d; const auto u = wsdr::request_usb3_fd(fd, &d); p->say(std::string("USB 3: ") + wsdr::usb3_switch_name(u) + (d.empty() ? "" : ", " + d));
    // USB 3 is needed: capturing without gaps is 160 MB a second (8 bytes, 20 million times).
    if (u == wsdr::Usb3Switch::Requested) err = "the adapter was on USB 2 and is changing to USB 3. Wait 3 seconds, then start again";
    else if (u != wsdr::Usb3Switch::NotNeeded) err = "the adapter is on USB 2. Unplug it, plug it in again and use a USB 3 cable or adapter";
  }
  if (!err.empty()) { p->state = "error"; p->error = err; std::lock_guard s(sm); g = std::move(r); return 0; }
  // - 8: tuned 8 MHz below the video [M: works; no other distance was tried], a multiple of 5 MHz as the channel numbers need.
  TxLabOpts o; o.fd = fd; o.goggles = goggles; o.vtx = vtx; o.channel_mhz = channel; o.centre_mhz = channel - 8; o.power = kLow + power / 2; o.capped = true; o.way = 0; o.live = true; o.keep_weak = !listen; o.autorate = true; o.tx_antenna = false; /* sending from the second antenna broke the link in every try, cause unknown: docs/RTL8812BU.md */ o.pace = 2; o.send = !listen;
  // When only listening the IDs are not used, but 0 would be refused. 0x19000001 belongs to nobody we know [G].
  if (listen) { o.goggles = o.vtx = 0x19000001; o.power = 0; o.capped = false; o.pace = 0; }
  TxLab::Out u; u.json = [p](const std::string &s) { p->json(s); }; u.video = [p](const uint8_t *d, size_t n) { p->picture(d, n); };
  u.file = [](const std::string &, const uint8_t *, size_t) {};   // recordings of the air: not kept here
  u.message = [p](const std::vector<uint8_t> &b) { if (b.size() > 2 && b[0] == 0x20 && b[1] == 0x42) p->osd.feed(&b[2], b.size() - 2, nowms()); };
#ifdef T4U_SIM   // tests on a PC without an adapter
  extern void sim_send(int, const uint8_t *, size_t); u.send = sim_send;
#endif
  { std::lock_guard s(sm); g = std::move(r); } p->opts = o; p->up = u; p->lab = std::make_unique<TxLab>(o, u); if (more) p->lab->ask(3); p->again = std::thread([p] { p->supervise(); }); return 1;
}
void t4u_stop(void) { std::lock_guard l(gm); if (g) { { std::lock_guard k(g->m); g->end = true; } g->cv.notify_all(); if (g->again.joinable()) g->again.join(); if (g->lab) if (auto w = g->lab->weak(); !w.empty()) lastweak = std::move(w); g->lab.reset(); std::lock_guard k(g->m); g->state = "stopped"; } }
int t4u_active(void) { std::lock_guard s(sm); return g != nullptr; }
void t4u_quality(int m) { std::lock_guard l(gm); more = m != 0; if (!g) return; std::lock_guard k(g->labm); if (g->lab) g->lab->ask(m ? 3 : 2); }
// 56 quarter dB = 28 steps: 12 + 28 = 40, the highest step txlab.cpp allows at all.
void t4u_power(int q) { power = std::clamp(q, 0, 56); }
void t4u_note(const char *s) { keep(s); }
// 1007 and 867: the usual numbers of free pages, a line for every start that says nothing.
size_t t4u_log(char *b, size_t n) { std::lock_guard l(lgm); std::string o; for (auto &s : lines) if (s.find("free pages 1007") == std::string::npos && s.find("free pages 867") == std::string::npos) o += s + "\n"; if (n < 2) return 0; if (o.size() + 1 > n) o.erase(0, o.size() + 1 - n); std::memcpy(b, o.c_str(), o.size() + 1); return o.size(); }
size_t t4u_weak(uint8_t *b, size_t n) { std::lock_guard l(gm); std::vector<uint8_t> v; if (g) { std::lock_guard k(g->labm); if (g->lab) v = g->lab->weak(); } const auto &w = v.empty() ? lastweak : v; if (b && n >= w.size()) std::copy(w.begin(), w.end(), b); return w.size(); }
size_t t4u_osd(int known, uint16_t *b, size_t n) { std::lock_guard s(sm); if (!g) return 0; const auto v = g->osd.screen(known); if (v.size() > n) return 0; std::copy(v.begin(), v.end(), b); return v.size(); }
size_t t4u_status(char *b, size_t n) {
  std::lock_guard s(sm); if (!g) return 0; Run &r = *g; std::lock_guard l(r.m); const std::string &j = r.live; const int64_t t = nowms();
  std::string tl; { std::istringstream ss(r.tel); std::string k, v; while (ss >> k >> v) tl += (tl.empty() ? "" : ",") + ("\"" + k + "\":" + (k == "agc" ? "[" + v + "]" : v)); }
  char x[1300]; std::snprintf(x, sizeof x, "\"link\":%s,\"mbit\":%.2f,\"blocks\":0,\"captures\":%.0f,\"fps\":%.1f,\"pictures\":%.0f,\"lost\":%.0f,\"got\":%.0f,\"dropped\":%.0f,\"sent\":%.0f,\"missed\":%.0f,\"stall_us\":%.0f,\"relinks\":%.0f,\"gain\":%.0f,\"level\":%.0f,\"evm\":%.1f,\"cost_us\":%.0f,\"threads\":%d,\"tel_age\":%lld,\"osd_frames\":%d,\"osd_bad\":%d,\"power\":%d,\"power_max\":%d,\"losses\":%d,\"longest_ms\":%lld,\"worst_ms\":%d,\"restarts\":%d,\"run_s\":%lld,\"more\":%s,\"air_ms\":%.1f",
    val(j, "link") == "true" ? "true" : "false", num(j, "mbit"), num(j, "banks"), num(j, "fps"), num(j, "pics"), num(j, "lost"), num(j, "got"), num(j, "dropped"), num(j, "sent"), num(j, "missed"), num(j, "air_max") * 1000, num(j, "relinks"), num(j, "igi"), num(j, "level"), num(j, "evm"), num(j, "cost_us"), r.threads, (long long)(r.telat ? t - r.telat : -1), r.osd.frames(), r.osd.bad(), (r.idx - kLow) * 2, (r.top - kLow) * 2, r.losses, (long long)r.longest, r.worst, r.restarts, (long long)(r.since ? (t - r.since) / 1000 : 0), num(j, "step") >= 3 ? "true" : "false", num(j, "air_ms"));
  const std::string o = "{\"state\":\"" + r.state + "\",\"error\":\"" + esc(r.error) + "\",\"chip\":\"RTL8812BU\",\"cmd\":\"\",\"cmd_state\":\"\"," + x + ",\"channel\":" + std::to_string(r.channel) + ",\"vtx\":\"" + hex8(r.vtx) + "\",\"bind\":\"off\",\"problem\":\"\"" + (r.heardg.empty() ? "" : ",\"heard_goggles\":\"" + r.heardg + "\"") + (r.heardv.empty() ? "" : ",\"heard_vtx\":\"" + r.heardv + "\"") + ",\"tel\":{" + tl + "}}";
  if (o.size() + 1 > n) return 0; std::memcpy(b, o.c_str(), o.size() + 1); return o.size();
}
