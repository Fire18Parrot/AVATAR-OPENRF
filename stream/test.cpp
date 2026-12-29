// The video path at the real 7.163 ms beat without a radio. IDs are placeholders unless given.
// stream_test ASSETS SECONDS OUT.bin < raw I420 1280x720                          WiFi packets: answers (72 for one antenna, 72 for two, the same for bind mode), then video
// stream_test -iq KIND COUNT OUT.cf32 ASSETS [VTX_ID GOGGLES_ID]  (< raw I420)    the signal itself for radios that send I/Q: 32-bit float I/Q, 22.4 MS/s, 119296 samples a burst. KIND: link, link2, bind, bind2 (2 = two-antenna layout), video
#include <algorithm>
#include <cmath>
#include <fstream>
#include "video.h"
using cf = std::complex<float>;
static void iq(int c, char **v) {
  const std::string kind = v[2]; const long n = atol(v[3]); auto id = [&](int k, uint32_t d) { return c > k ? uint32_t(strtoul(v[k], nullptr, 16)) : d; }; const uint32_t vtx = id(6, 0x1900a1b2), gog = id(7, 0x1900c3d4);
  // 4096 + 115200: start signal and burst.
  FILE *o = fopen(v[4], "wb"); if (!o) { perror(v[4]); exit(1); } constexpr size_t N = 4096 + 115200;
  auto put = [&](long at, const Live &l, const cf *b) { double e = 0; for (int i = 0; i < 115200; i++) e += std::norm(b[i]); std::vector<cf> x(N); l.F.air(b, float(std::sqrt(e / 115200)), x.data()); fseek(o, long(at * N * sizeof(cf)), SEEK_SET); fwrite(x.data(), sizeof(cf), N, o); };
  if (kind != "video") {
    // 24 and 4: the numbering of messages and records as in video.h, answers().
    const bool pair = kind.rfind("bind", 0) == 0, two = kind.back() == '2'; if (!pair && kind.rfind("link", 0)) { fprintf(stderr, "KIND: link, link2, bind, bind2 or video\n"); exit(2); } Live l(v[5], "/dev/null", gog, vtx); std::vector<cf> b(115200);
    for (long j = 0; j < n; j++) { uint8_t r3[1728]; const auto u = pair ? l.pairing(int(j)) : l.message(24 * (j + 1)); for (int k = 0; k < 3; k++) Burst::record(r3 + 576 * k, unsigned(4 * j + k), u, {}); l.B.make(r3, unsigned(j), b.data(), true, two); put(j, l, b.data()); }
  // From burst 8 on: the first ones are still empty, the encoder has only begun.
  } else { std::mutex m; long done = 0; static Live l(v[5], "-", gog, vtx); long first = 8; l.iq = [&](long k, const std::vector<cf> &b) { std::lock_guard g(m); if (k >= first && k < first + n) { put(k - first, l, b.data()); done++; } }; auto t = std::chrono::steady_clock::now(); std::vector<uint8_t> f;
    // 7162960 ns: the frame of a VTX as first measured [M]; the .1 us to the later value does not matter here.
    for (long i = 0;; i++) { { std::lock_guard g(m); if (done >= n) break; } std::this_thread::sleep_until(t + std::chrono::nanoseconds(7162960 * i)); l.take(f); } }
  fflush(o); printf("%ld bursts of %zu samples\n", n, N); fflush(stdout); _exit(0);
}
int main(int c, char **v) {
  if (c >= 6 && std::string(v[1]) == "-iq") iq(c, v); if (c < 4) { fprintf(stderr, "stream_test ASSETS SECONDS OUT.bin < I420   or   stream_test -iq KIND COUNT OUT.cf32 ASSETS [VTX_ID GOGGLES_ID]\n"); return 2; }
  // .4 s: until the first packets are ready.
  Live l(v[1], "-", 0x1900c3d4, 0x1900a1b2); std::this_thread::sleep_for(std::chrono::milliseconds(400)); std::ofstream o(v[3], std::ios::binary); for (bool pair : {false, true}) for (bool two : {false, true}) for (auto &a : l.answers(two, pair)) o.write((char *)a.data(), a.size());
  auto t = std::chrono::steady_clock::now(); const long n = long(atof(v[2]) / .00716296); std::vector<uint8_t> f;
  // 700: 5 s of packets are enough to look at. 279 = 2 s.
  for (long i = 0; i < n; i++) { std::this_thread::sleep_until(t + std::chrono::nanoseconds(7162960 * i)); if (l.take(f) && i < 700) o.write((char *)f.data(), f.size()); if (i % 279 == 278 || i == n - 1) printf("%ld pictures, %ld dropped, %ld bursts, %ld not ready in time, encoder %.1f ms, packet %.1f ms\n", long(l.npic), long(l.dropped), long(l.nburst), long(l.under), double(l.encms), double(l.pktms)); }
  fflush(stdout); if (l.dh) fflush(l.dh); if (l.dr) fflush(l.dr); _exit(0);
}
