// Live video: raw I420 1280x720 pictures from a pipe -> x265 (key pictures only) -> the VTX's own headers -> records -> bursts -> WiFi packets, one every 7.163 ms.
// Labels: [M] measured on the goggles or on recordings of a VTX, [C] read from the goggles' program, [G] a guess (chosen, worked, nothing else
// compared);
// explained in docs/RESEARCH.md of AVATAR-SBC-VRX.
// [M] a stream the goggles show needs all of this: the VTX's own parameter sets and slice header, 12 slices, an SEI before and after each picture, a
// message
// with the picture format, burst headers that count as new data, and each record sent once.
#pragma once
#include <sys/resource.h>
#include <unistd.h>
#include <fcntl.h>
#include <fstream>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <x265.h>
#include "burst.h"
#include "fastpkt.h"
struct Bits {   // reads a NAL without its emulation bytes, writes with them
  std::vector<uint8_t> b; size_t p = 0; explicit Bits(const uint8_t *d, size_t n) { int z = 0; for (size_t i = 0; i < n; i++) { if (z >= 2 && d[i] == 3) { z = 0; continue; } b.push_back(d[i]); z = d[i] ? 0 : z + 1; } }
  unsigned u(int n) { unsigned v = 0; while (n--) { v = v << 1 | (b[p >> 3] >> (7 - (p & 7)) & 1); p++; } return v; } unsigned ue() { int z = 0; while (!u(1)) z++; return (1u << z) - 1 + (z ? u(z) : 0); }
};
struct Put { std::vector<uint8_t> b; int n = 0; void u(unsigned v, int k) { while (k--) { if (!(n & 7)) b.push_back(0); b.back() |= (v >> k & 1) << (7 - (n & 7)); n++; } } void ue(unsigned v) { v++; int k = 32 - __builtin_clz(v); u(0, k - 1); u(v, k); } };
inline void nal(std::vector<uint8_t> &o, const std::vector<uint8_t> &r) { o.insert(o.end(), {0, 0, 0, 1}); int z = 0; for (uint8_t v : r) { if (z >= 2 && v <= 3) { o.push_back(3); z = 0; } o.push_back(v); z = v ? 0 : z + 1; } }
inline std::vector<uint8_t> msgwrap(const std::vector<uint8_t> &p) { std::vector<uint8_t> h = {0xff, 0x5a, 0x0f, uint8_t(p.size()), uint8_t(p.size() >> 8)}; unsigned s = 0; for (int v : h) s += v; h.push_back(uint8_t(s)); h.insert(h.end(), p.begin(), p.end()); s = 0; for (int v : p) s += v; h.push_back(uint8_t(s)); h.push_back(uint8_t(s >> 8)); const uint8_t n = uint8_t(h.size()); h.insert(h.begin(), {n, 0, n, 0}); return h; }
struct Live {
  static constexpr int W = 1280, H = 720; int fps, kbit, depth, cu; Burst B; FastPkt F; std::vector<uint8_t> sps, pps, vps; int fd; std::atomic<bool> stop{false}; std::atomic<bool> idle{false}, wantkey{true}; std::function<void(long, const std::vector<std::complex<float>> &)> iq; std::vector<std::thread> T;   // idle: nobody watches, do not encode; iq: gets every video burst too
  // 69.42: shown by the goggles as 69.46, since the VTX counts in steps of .4825. A number nobody takes for a real reading.
  uint32_t gog, vtx, fmtc = uint32_t(time(nullptr)); double temp;
  std::mutex mv; std::deque<std::vector<uint8_t>> pics; size_t off = 0; std::atomic<long> npic{0}, dropped{0}, under{0}, nburst{0}; std::atomic<double> encms{0}, pktms{0}; std::vector<uint8_t> stat; FILE *dh = nullptr, *dr = nullptr;
  std::mutex mq; std::condition_variable cq; std::map<long, std::vector<uint8_t>> ready; long next = 0, want = 0; long rec = 0;
  static int env(const char *n, int d) { return getenv(n) ? atoi(getenv(n)) : d; }
  // 1450 kbit/s [M]: three records of 560 bytes in 7.163 ms would be 1876; messages, SEI, the empty bursts and the swings of the encoder need the rest.
  // Four packets ahead and four threads: one packet takes longer to make than a frame lasts on some computers [G].
  Live(const std::string &dir, const char *in, uint32_t g, uint32_t v) : fps(env("FPS", 30)), kbit(env("KBIT", 1450)), depth(env("DEPTH", 4)), cu(env("CU", 8)), B(dir + "/burst.tab"), F(dir + "/packet.tab"), gog(g), vtx(v), temp(getenv("TEMP_C") ? atof(getenv("TEMP_C")) : 69.42) {
    // CU 16 (for tests): one field of the VTX's SPS is changed from 8 to 16 pixels as smallest block. Everything in front of it has to be read to find
    // it.
    vps = B.ps[0]; sps = B.ps[1]; pps = B.ps[2]; if (cu == 16) { Bits r(sps.data(), sps.size()); r.u(16 + 4); const unsigned sub = r.u(3); r.u(1 + 96); r.ue(); r.ue(); r.ue(); r.ue(); const unsigned cw = r.u(1); r.ue(); r.ue(); r.ue(); r.u(1); r.ue(); r.ue(); r.ue(); const size_t at = r.p; if (sub || cw || r.u(6) != 0b100100) { std::puts("unexpected SPS"); std::exit(1); } Put w; w.b = r.b; for (int i = 0; i < 6; i++) { const size_t q = at + i; w.b[q >> 3] = uint8_t((w.b[q >> 3] & ~(0x80 >> (q & 7))) | ((0b010011 >> (5 - i) & 1) << (7 - (q & 7)))); } sps = w.b; std::vector<uint8_t> o; nal(o, sps); sps.assign(o.begin() + 4, o.end()); }
    fd = std::string(in) == "-" ? 0 : open(in, O_RDONLY); if (fd < 0) { std::perror(in); std::exit(1); } if (getenv("DUMPH")) dh = std::fopen(getenv("DUMPH"), "wb"); if (getenv("DUMPR")) dr = std::fopen(getenv("DUMPR"), "wb");
    std::ifstream sf(dir + "/status.bin", std::ios::binary); stat.assign(std::istreambuf_iterator<char>(sf), {});
    B.NH = std::min(B.NH, env("HDRS", 40));   // all 40 recorded headers: with a shorter loop the goggles take every burst for a repeat and show nothing
    T.emplace_back([this] { encoder(); }); for (int i = 0; i < env("WORKERS", 4); i++) T.emplace_back([this, i] { worker(i); });
  }
  ~Live() { stop = true; cq.notify_all(); for (auto &t : T) t.join(); if (dh) std::fclose(dh); if (dr) std::fclose(dr); }
  bool readall(uint8_t *d, size_t n) { while (n) { const ssize_t k = ::read(fd, d, n); if (k <= 0) return false; d += k; n -= size_t(k); } return true; }
  void encoder() {
    // 10 s and 5 s [G]: a goggle that missed something shows a damaged picture until the next whole one.
    const bool intra = env("INTRA", 0); long sinceKey = 0; int early = 5 * fps; const int every = env("KEYS", 10) * fps;   // a whole picture at the start, after a loss and every 10 s; otherwise only what changed
    // 2 of 40: see special().
    const int kbit = this->kbit * 38 / 40;   // 2 of 40 bursts carry no video
    x265_param *p = x265_param_alloc(); x265_param_default_preset(p, "ultrafast", "zerolatency"); auto set = [&](const char *k, const std::string &v) { if (x265_param_parse(p, k, v.c_str())) std::printf("x265: %s=%s refused\n", k, v.c_str()); };
    p->sourceWidth = W; p->sourceHeight = H; p->fpsNum = unsigned(fps); p->fpsDenom = 1; p->internalCsp = X265_CSP_I420; p->logLevel = X265_LOG_ERROR;
    // [M] slices and the parts of the picture format (sao, ctu, amp, tskip, max-merge and so on) must be what the VTX's parameter sets say, or the
    // goggles
    // decode rubbish. vbv: one picture may take the room of two; more would come too late. Speed settings [G].
    for (auto &[k, v] : std::vector<std::pair<const char *, std::string>>{{"rd", "3"}, {"slices", "12"}, {"weightp", "0"}, {"signhide", "0"}, {"constrained-intra", "1"}, {"tskip", "1"}, {"max-merge", "2"}, {"keyint", intra ? "1" : "-1"}, {"min-keyint", "1"}, {"scenecut", "0"}, {"open-gop", "0"}, {"bframes", "0"}, {"repeat-headers", "1"}, {"bitrate", std::to_string(kbit)}, {"vbv-maxrate", std::to_string(kbit * 107 / 100)}, {"vbv-bufsize", std::to_string(2 * kbit / fps)}, {"info", "0"}, {"ref", "1"}, {"level-idc", "5.0"}, {"frame-threads", "1"}, {"rc-lookahead", "0"}, {"pools", std::to_string(env("ENC", 12))}, {"strong-intra-smoothing", "1"}, {"amp", "0"}, {"aq-mode", "1"}, {"sao", "1"}, {"ctu", "64"}, {"min-cu-size", std::to_string(cu)}, {"qg-size", "32"}, {"tu-intra-depth", "1"}, {"tu-inter-depth", "1"}}) set(k, v);
    // 36: about right for the first picture of a screen at this rate [G].
    // x265 knows the time between pictures, so the bits are counted in pictures: kbit * 125 / fps = bytes in one.
    x265_encoder *e = x265_encoder_open(p); if (!e) { std::puts("x265 did not open"); return; } x265_picture *pic = x265_picture_alloc(); std::vector<uint8_t> y(W * H * 3 / 2), n2 = y; auto t0 = std::chrono::steady_clock::now(); long k = 0, pts = 0; int keyqp = 36; const double keyroom = env("KEYROOM", 2) * kbit * 125. / fps;   // room for a whole picture: that of 2 pictures
    while (!stop && readall(y.data(), y.size())) { if (idle) { wantkey = true; early = 5 * fps; continue; } if (!intra) { std::lock_guard l(mv); if (pics.size() > (off ? 1u : 0u)) { dropped++; continue; } }   // the last one still waits: leave this one out before it is encoded, later ones build on it
      x265_picture_init(p, pic); pic->planes[0] = y.data(); pic->planes[1] = y.data() + W * H; pic->planes[2] = y.data() + W * H * 5 / 4; pic->stride[0] = W; pic->stride[1] = pic->stride[2] = W / 2; pic->pts = pts++; if (early > 0) early--; bool key = wantkey.exchange(false) || sinceKey >= (early > 0 ? std::min(fps, every) : every) || intra;   /* the goggles may miss the first whole picture while their decoder starts: one every second for 5 s */
      // Encoded again at most three times, and only while it gets better: each try costs a whole picture's time.
      if (key) pic->sliceType = X265_TYPE_IDR, sinceKey = 0; x265_nal *nl; uint32_t nn = 0; bool fail = false; const auto ta = std::chrono::steady_clock::now(); for (int tries = 0;; tries++) {
        const int used = keyqp; if (key && !intra) pic->forceqp = used + 1;   // x265 makes the first whole picture 8 times too big: choose its quality here, and encode it again if it does not fit
        fail = x265_encoder_encode(e, &nl, &nn, pic, nullptr) < 0 || (!nn && x265_encoder_encode(e, &nl, &nn, nullptr, nullptr) < 0); if (fail || !key || intra) break;
        // 4.5 steps of QP halve the size (6 by the rule of thumb for noise-free pictures) [G]. 1.4: a little too big is still better than another try
        // [G].
        double z = 0; for (uint32_t i = 0; i < nn; i++) z += nl[i].sizeBytes; keyqp = std::clamp(used + int(std::lround(4.5 * std::log2(std::max(z, 1.) / keyroom))), 18, 51); if (z < 1.4 * keyroom || keyqp <= used || tries == 3) break; pic->pts = pts++;
      }
      if (fail) break;   /* with several slices x265 keeps each picture until the next call: ask at once, saves a picture of delay */ const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ta).count(); encms = encms * .95 + ms * .05; if (!nn) continue;
      // The VTX's own sets instead of x265's.
      std::vector<uint8_t> o; if (key) for (auto *q : {&vps, &sps, &pps}) { o.insert(o.end(), {0, 0, 0, 1}); o.insert(o.end(), q->begin(), q->end()); }
      // 2000000: any start will do, but not 0 [G]. The layout of both SEI messages: [M] recorded from a VTX (number of the picture, time in
      // microseconds).
      k++; const uint32_t us = uint32_t(2000000 + std::chrono::duration<double, std::micro>(ta - t0).count()); const uint8_t t4[4] = {uint8_t(us), uint8_t(us >> 8), uint8_t(us >> 16), uint8_t(us >> 24)}; std::vector<uint8_t> a = {0x4e, 1, 5, 0x19}; a.insert(a.end(), 13, 0xff); a.insert(a.end(), {0x2a, uint8_t(k >> 8), uint8_t(k), 4}); a.insert(a.end(), t4, t4 + 4); a.insert(a.end(), {0, 0, 0, 0, 0x80}); nal(o, a);
      static FILE *dx = getenv("DUMPX") ? std::fopen(getenv("DUMPX"), "wb") : nullptr; if (dx) { for (uint32_t i = 0; i < nn; i++) std::fwrite(nl[i].payload, 1, nl[i].sizeBytes, dx); std::fflush(dx); }
      for (uint32_t i = 0; i < nn; i++) { const uint8_t *d = nl[i].payload; size_t z = nl[i].sizeBytes; while (z && !*d) d++, z--; d++, z--; if ((d[0] >> 1 & 63) < 32) slice(o, d, z, uint32_t(sinceKey)); } sinceKey++;
      a = {0x50, 1, 5, 0x11}; a.insert(a.end(), 9, 0xff); a.insert(a.end(), t4, t4 + 4); a.insert(a.end(), {0x2a, uint8_t(k >> 8), uint8_t(k), 0, 0x80}); nal(o, a); if (dh) std::fwrite(o.data(), 1, o.size(), dh);
      std::lock_guard l(mv); npic++; while (intra && pics.size() > (off ? 2u : 1u)) { pics.erase(pics.begin() + (off ? 1 : 0)); dropped++; } pics.push_back(std::move(o)); }   // key pictures only: a whole one not yet begun may be dropped
    x265_picture_free(pic); x265_encoder_close(e); x265_param_free(p); std::puts("picture source ended"); std::fflush(stdout);
  }
  // [M] the goggles' decoder is set up from the VTX's sets, and in these the reference pictures are listed once for all; x265 writes them into each
  // slice.
  static void slice(std::vector<uint8_t> &o, const uint8_t *d, size_t z, uint32_t poc) {   // x265's slice header -> the VTX's way; poc: pictures since the last key picture
    const int type = d[0] >> 1 & 63; const bool key = type >= 16 && type < 24; auto odd = [](const char *t) { static bool told = false; if (!told) { told = true; std::printf("x265 slice: %s not handled\n", t); } };
    Bits r(d, z); Put w; r.u(16); w.u(d[0] & 0x81 | (key ? 19 : 1) << 1, 8); w.u(d[1], 8); const unsigned first = r.u(1); w.u(first, 1); if (key) w.u(r.u(1), 1); w.ue(r.ue()); if (!first) { w.u(0, 1); w.u(r.u(8), 8); } const unsigned st = r.ue(); w.ue(st); if (st == 0) odd("B");
    if (!key) { r.u(8); w.u(poc, 8); if (r.u(1)) odd("reference set in the SPS"); const unsigned neg = r.ue(), pos = r.ue(); if (!neg || pos) odd("reference set"); for (unsigned q = 0; q < neg && q < 16; q++) { const unsigned delta = r.ue(); r.u(1); if (!q && delta) odd("reference other than the picture before"); }   // x265 may list older pictures too; with one active reference only the first is used
      w.u(1, 1); w.u(0, 1); w.u(r.u(1), 1); }   // the VTX's set 0: the picture before
    w.u(r.u(2), 2); if (st == 1) { if (r.u(1)) odd("number of references"); w.u(0, 1); w.ue(r.ue()); } w.ue(r.ue()); w.u(0, 1); if (r.ue()) odd("entry points");
    r.u(1); while (r.p & 7) r.u(1); w.u(1, 1); while (w.n & 7) w.u(0, 1); while (r.b.size() && !r.b.back()) r.b.pop_back(); w.b.insert(w.b.end(), r.b.begin() + long(r.p >> 3), r.b.end()); nal(o, w.b);
  }
  // [M] taken from recordings of a VTX in bind mode; the meaning of the nine pairs in M is not known. ffffffff: names no goggles.
  std::vector<uint8_t> pairing(int j) { static const uint8_t M[9][2] = {{0x82, 0}, {0x57, 1}, {0x54, 1}, {0x62, 1}, {0x67, 1}, {0x4c, 1}, {0x42, 1}, {0x57, 1}, {0x74, 1}}; std::vector<uint8_t> p = {1, 0x41, 2, 0xff, 0xff, 0xff, 0xff}; for (int i = 3; i >= 0; i--) p.push_back(uint8_t(vtx >> (8 * i))); p.insert(p.end(), {0x4e, 0x8a, M[j % 9][0], M[j % 9][1], 0, 0x8a, 0, 0, 0, 0, 0x20, 0x1e, 0x68, 0x29, 0x68, 0x30, 0x68, 0x2d}); return msgwrap(p); }
  std::vector<uint8_t> message(long k) {   // k counts records
    // 24 records = 8 bursts for one round of messages [M: as in recordings].
    const long b = k / 24; const int m = int(k % 24); auto id = [](std::vector<uint8_t> &p, uint32_t v) { for (int i = 3; i >= 0; i--) p.push_back(uint8_t(v >> (8 * i))); };
    // [M] the VTX's record with both IDs; the two forms alternate, the rest is copied and not understood.
    if (m == 0) { std::vector<uint8_t> p = {1, 0xd4, 2}; id(p, gog); id(p, vtx); const bool o = b & 1; p.insert(p.end(), {0x01, 0x8b, uint8_t(o ? 0x4a : 0x37), 0, 0, 0x8b, 1, 0, 0, 0, uint8_t(o ? 0x24 : 0x21), uint8_t(o ? 0x1d : 0x1c), 0x68, 0x29, 0x68, 0x30, 0x68, 0x2d}); return msgwrap(p); }
    // [C, M] picture format: without it the goggles answer but show nothing. fmtc: a number that must be new after each start, so the time is taken.
    if (m == 12) { std::vector<uint8_t> p = {4}; for (uint32_t v : {0u, 0u, 1280u, 720u, 60u, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, fmtc}) for (int i = 0; i < 4; i++) p.push_back(uint8_t(v >> (8 * i))); return msgwrap(p); }
    // [C] degrees = (4825 * raw - 777000) / 10000, from the goggles' menu program. From 300 on it shows 50.00.
    if (m == 6 && k % 72 == 6 && stat.size() > 20) { auto s = stat; const int raw = std::min(65535, std::max(0, int(std::lround((temp * 1e4 + 777000) / 4825)))); s[3] = uint8_t(raw >> 8); s[4] = uint8_t(raw); std::vector<uint8_t> h = {0xff, 0x5a, 0, 4, 0, 0, uint8_t(s.size()), uint8_t(s.size() >> 8), 0, 0}; unsigned a = 0; for (int v : h) a += v; h.push_back(uint8_t(a)); a = 0; for (int v : s) a += v; h.push_back(uint8_t(a)); h.push_back(uint8_t(a >> 8)); std::vector<uint8_t> p = {0x20, 0x0e}; p.insert(p.end(), h.begin(), h.end()); p.insert(p.end(), s.begin(), s.end()); return msgwrap(p); }
    return {};
  }
  void records(uint8_t *r3, bool empty) { std::lock_guard l(mv); if (empty) { for (int j = 0; j < 3; j++) Burst::record(r3 + 576 * j, unsigned(rec ? rec - 1 : 0), message(rec ? rec - 1 : 0), std::vector<uint8_t>()); return; }   // no video, the number stands still
    // 560 bytes: what a robust block holds besides its two heads. What does not fit begins the next record, without filling bytes.
    for (int j = 0; j < 3; j++) { const auto u = message(rec); std::vector<uint8_t> v; const size_t m = 560 - u.size(); while (v.size() < m && !pics.empty()) { auto &p = pics.front(); const size_t n = std::min(m - v.size(), p.size() - off); v.insert(v.end(), p.begin() + long(off), p.begin() + long(off + n)); off += n; if (off == p.size()) { pics.pop_front(); off = 0; } } Burst::record(r3 + 576 * j, unsigned(rec), u, v); rec++; } if (dr) std::fwrite(r3, 1, 1728, dr); }
  bool special(long n) const { const int h = int(n % B.NH); return h == 13 || h == 27; }   // these recorded headers announce something else in blocks 0 and 1 (the VTX does that every 14 bursts): video sent there is always lost, so they stay empty
  // [M] a burst made empty on purpose was reported lost 8 bursts later; 7 and 9 for safety [G].
  bool expected(long n, unsigned failed) const { return !(failed & 4) && (special(n - 7) || special(n - 8) || special(n - 9)); }   // a loss reported now, n = the burst just handed over: reports come 8 bursts later
  // 7919 and 104729 (below): primes, so that no two threads fill in the same random bits.
  void worker(int id) { setpriority(PRIO_PROCESS, 0, -5); FastPkt::Work w; w.rng += uint64_t(id) * 7919; std::vector<std::complex<float>> x(115200); while (true) { long n; uint8_t r3[1728]; { std::unique_lock l(mq); cq.wait(l, [&] { return stop || next < want + depth; }); if (stop) return; n = next++; records(r3, special(n)); } const auto t = std::chrono::steady_clock::now(); B.make(r3, unsigned(n), x.data()); static const int kill = env("KILL", -1); if (kill >= 0 && n % B.NH == kill) std::fill(x.begin(), x.end(), std::complex<float>(1e-3f, 0));   // KILL=N (for tests): burst N of the header loop stays empty, to see when its loss is reported
      if (iq) iq(n, x); std::vector<uint8_t> o(size_t(F.NB)); F.make(x.data(), o.data(), w); pktms = pktms * .98 + .02 * std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); { std::lock_guard l(mq); ready.emplace(n, std::move(o)); } cq.notify_all(); } }
  // the answers that bring the link up: the same message in every block, no video
  std::vector<std::vector<uint8_t>> answers(bool two, bool pair = false, int n = 72) {   // pair: for goggles in bind mode, names nobody and has the pair flag
    // 72 = half a second, repeated until the goggles go on [G].
    std::vector<std::vector<uint8_t>> o(size_t(n), std::vector<uint8_t>(size_t(F.NB))); std::atomic<int> i{0}; std::vector<std::thread> t; for (int k = 0; k < 8; k++) t.emplace_back([&, k] { FastPkt::Work w; w.rng += uint64_t(k) * 104729; std::vector<std::complex<float>> x(115200); for (int j; (j = i++) < n;) { uint8_t r3[1728]; const auto u = pair ? pairing(j) : message(24L * (j + 1)); for (int b = 0; b < 3; b++) Burst::record(r3 + 576 * b, unsigned(4 * j + b), u, {}); B.make(r3, unsigned(j), x.data(), true, two); F.make(x.data(), o[size_t(j)].data(), w); } }); for (auto &q : t) q.join(); return o; }
  bool take(std::vector<uint8_t> &o) { std::lock_guard l(mq); auto i = ready.find(want); if (i == ready.end()) { under++; return false; } o = std::move(i->second); ready.erase(i); want++; nburst++; cq.notify_all(); return true; }
};
