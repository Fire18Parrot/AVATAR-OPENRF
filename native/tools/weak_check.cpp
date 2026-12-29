// weak_check: how weak may the video get? Makes VTX blocks (two-antenna layout with the silent second port, one echo 0.56 us later), adds noise,
// and counts what decoder.h reads. No files but the tables, no radio.
//   g++ -std=c++20 -O3 -ffast-math -msse4.1 -Inative/avatar native/tools/weak_check.cpp -o weak_check && ./weak_check app/src/main/assets/tables.bin
#include <chrono>
#include <complex>
#include <random>
#include <sstream>
#include <vector>
#include <cstring>
#define private public   // the generator uses the decoder's own pilot, scrambler and bit-order tables the other way round
#include "decoder.h"
#undef private
using namespace avrx; using cd = std::complex<double>;

// One random block with M bits per carrier as samples at 20 MS/s: whole codewords, record heads, rows 14 to 25 of the burst with random neighbours.
struct Maker {
  const Tables &T; Decoder D; std::mt19937 g{4}; std::vector<std::vector<uint64_t>> A; std::vector<int> pivot; int low = 2304;
  static int get(const std::vector<uint64_t> &r, int b) { return int(r[size_t(b >> 6)] >> (b & 63) & 1); }
  explicit Maker(const Tables &t) : T(t), D(t), A(size_t(D.mt), std::vector<uint64_t>(37, 0)) {   // the parity checks, solved for the parity bits
    const int mt = D.mt; auto flip = [](std::vector<uint64_t> &r, int b) { r[size_t(b >> 6)] ^= 1ull << (b & 63); };
    for (int i = 0; i < mt; i++) { for (int e = T.start[i]; e < T.start[i + 1]; e++) flip(A[i], T.edge[e]); if (T.target[i]) flip(A[i], 2304); }
    int rank = 0; for (int c = 2303; c >= 0 && rank < mt; c--) { int p = -1; for (int i = rank; i < mt && p < 0; i++) if (get(A[i], c)) p = i; if (p < 0) continue;
      std::swap(A[p], A[rank]); for (int i = 0; i < mt; i++) if (i != rank && get(A[i], c)) for (int k = 0; k < 37; k++) A[i][k] ^= A[rank][k]; pivot.push_back(c); low = std::min(low, c); rank++; }
  }
  std::vector<cf> block(int M, int seq) {
    // 280 of 288 bytes: 8 are the head. 28: where the first word of a 64QAM block stands, see decoder.h.
    const int nw = 8 * M, nr = nw / 2, turn = M == 6 ? 28 : 0, len = 280 * nr; std::vector<uint8_t> o(size_t(nr) * 288); for (auto &x : o) x = uint8_t(g());
    for (int r = 0; r < nr; r++) { const uint8_t h[8] = {uint8_t(seq), uint8_t(len >> 8), uint8_t(len), 0, 0, 0, 0, 0x5a}; std::memcpy(&o[size_t(r) * 288], h, 8); }
    const auto &ga = M == 6 ? T.gather : D.gat[M / 2 - 1]; std::vector<uint8_t> air(size_t(12) * ND * M);
    for (int w = 0; w < nw; w++) { std::vector<uint8_t> c(2304, 0); const int src = ((w - turn) % nw + nw) % nw;
      // 5097: start of the scrambler, see decoder.h.
      for (int b = 0; b < 1152; b++) { const size_t k = size_t(src) * 1152 + size_t(b); c[size_t(b / 96 * 96 + (b % 96 + 1) % 96)] = uint8_t((o[k >> 3] >> (7 - (k & 7)) & 1) ^ T.seq[(5097 + k) % 32767]); }
      for (size_t i = 0; i < pivot.size(); i++) { int x = get(A[i], 2304); for (int j = 0; j < low; j++) if (get(A[i], j)) x ^= c[size_t(j)]; c[size_t(pivot[i])] = uint8_t(x); }
      for (int i = 0; i < 2304; i++) air[size_t(ga[size_t(w) * 2304 + size_t(i)])] = c[size_t(i)]; }
    // sqrt(42), sqrt(10), sqrt(2): they give each constellation the same mean power. Echo of .45 [G].
    const int Q = 1 << M / 2, H = M / 2; const double amp = M == 6 ? 6.4807407 : M == 4 ? 3.1622777 : 1.4142136; std::uniform_real_distribution<double> U; const cd echo = std::polar(.45, U(g) * 6.28); std::vector<cf> x(32256, 0);
    for (int r = 10; r < 27; r++) { std::vector<cd> X(NC, 0); const int comb = r & 1 ? 0 : 1; for (int k = comb; k < NP; k += 2) X[size_t(D.pos[1][r][k])] = D.sg[1][r][k];
      const int k2 = (r - 2) / 2, port = D.K[D.pos[1][r][comb]] & 1, a = k2 % 3 == 1 ? 1 : -1, row = (2 * k2 + (((5 >> (k2 % 3)) & 1) ^ port)) % 12;
      for (int d = 0; d < ND; d++) { double s[2]; for (int q = 0; q < 2; q++) { int gray = 0; for (int b = 0; b < H; b++) { const int bit = (r - 2) / 12 == 1 ? air[size_t((row * ND + d) * M + q * H + b)] : int(g() & 1); gray = gray << 1 | (bit ^ !(q == 0 && b == 0)); }
          int l = gray; for (int y = gray >> 1; y; y >>= 1) l ^= y; s[q] = (2 * l - (Q - 1)) / amp; }
        X[size_t(D.dat[1][r][d])] = (r & 1 ? cd(s[0], -s[1]) * double(port ? -a : a) : cd(s[0], s[1])) * double(D.scr[1][r][d]); }
      const double t0 = 3800 / 20e6 + (r - 14) * L / 22.4e6; const int from = std::max(0, int(std::ceil(t0 * 20e6))), to = std::min(32256, int(std::ceil((t0 + L / 22.4e6) * 20e6)));
      for (int i = 0; i < NC; i++) { const double f = D.K[i] * 22.4e6 / N; cd p = X[size_t(i)] * (1. + echo * std::polar(1., -2 * M_PI * f * 12.6 / 22.4e6)) * std::polar(1., 2 * M_PI * f * (from / 20e6 - t0 - CP / 22.4e6)); const cd st = std::polar(1., 2 * M_PI * f / 20e6); for (int n = from; n < to; n++) { x[size_t(n)] += cf(p); p *= st; } } }
    double e = 0; for (int i = 4000; i < 28000; i++) e += std::norm(x[size_t(i)]); const float k = float(200 / std::sqrt(e / 24000)); for (auto &v : x) v *= k; return x;
  }
};
int main(int argc, char **argv) {
  if (argc < 2) { std::printf("weak_check tables.bin\n"); return 1; }
  const Tables T(argv[1]); Maker m(T); std::mt19937 g(9); auto s12 = [](float v) { return uint64_t(uint32_t(std::clamp(int(std::lround(v)), -2048, 2047)) & 0xfff); };
  for (int M : {2, 4}) {
    std::vector<std::vector<cf>> tx; for (int i = 0; i < 8; i++) tx.push_back(m.block(M, i));
    std::printf("%s: signal over noise in each antenna, blocks read, time for one\n", M == 2 ? "QPSK" : "16QAM");
    // 80 blocks for each step [G]: enough to see where reading stops, few enough to wait for.
    for (int db : {20, 14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0}) {
      std::normal_distribution<float> n(0, float(200 * std::pow(10, -db / 20.) * M_SQRT1_2)); Decoder D(T); D.bits_hint = M; int ok = 0; const int count = 80; double ms = 0;
      for (int i = -2; i < count; i++) {                                         // two clean ones first: a running link
        const auto &x = tx[size_t(i + 8) % 8]; const cf turn = std::polar(.8f, i * 1.7f); std::vector<uint64_t> w(x.size()); const float k = i < 0 ? 0 : 1; D.lock_shift = i < 0 ? 999 : 0;
        for (size_t j = 0; j < x.size(); j++) { const cf a = x[j] + k * cf(n(g), n(g)), b = x[j] * turn + k * cf(n(g), n(g)); w[j] = s12(a.real()) | s12(a.imag()) << 12 | s12(b.imag()) << 32 | s12(b.real()) << 44; }
        const auto t = std::chrono::steady_clock::now(); const auto R = D.shot(w.data(), int(w.size())); if (i < 0) continue; ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); for (const auto &b : R.blocks) if (b.ok) { ok++; break; } }
      std::printf("  %2d dB  %3d of %d  %.1f ms\n", db, ok, count, ms / count); } }
}
