// The Avatar link's receiver: 819 us of samples in, video blocks out. From avrx/decoder2.h, made fast enough for a phone:
// own FFT, 8-bit error correction, and no search for what is already known. Reads the two-antenna layout with a silent second port (what the VTX sends for our own beacons).
// Each row then carries one stream: pilots on every 18th carrier only, the odd row of a pair conjugated. mix20: video centre minus tuning, in MHz.
// Labels: [M] measured on one board or on recordings, [C] read from firmware code, [G] a guess (chosen, worked, nothing else compared); explained in
// docs/RESEARCH.md of AVATAR-SBC-VRX. The signal itself was in no document: it comes from MH1412's work on the AR8030 family and from our own
// recordings [M]; the table is in docs/PORTING.md, section 4.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#include "fft2048.h"
#include "simd8.h"
namespace avrx {
using cf = std::complex<float>;
// 22.4 MS/s: 2048 points, prefix 256, 1728 carriers (-864 .. 864 without 0); 192 pilots and 1536 data carriers in each; 50 symbols a burst [M]
constexpr int N = 2048, CP = 256, L = 2304, NC = 1728, ND = 1536, NP = 192, ROWS = 50;

inline double bessel0(double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) { t *= x * x / (4. * k * k); s += t; } return s; }   // (not in the phone's C++ library)

struct Tables {
  std::vector<int> gather, edge, start, target, P, A, seq;
  Tables(const uint8_t *p, size_t len) {   // LOCAL: from memory
    size_t at = 0;
    for (auto *v : {&gather, &edge, &start, &target, &P, &A, &seq}) {
      int32_t n = 0; if (at + 4 > len) throw std::runtime_error("short tables"); std::memcpy(&n, p + at, 4); at += 4;
      if (n <= 0 || n > 1 << 20 || at + size_t(n) * 4 > len) throw std::runtime_error("bad tables");
      v->resize(n); std::memcpy(v->data(), p + at, size_t(n) * 4); at += size_t(n) * 4;
    }
  }
};

struct Record { int seq = -1, len = 0; std::vector<uint8_t> data, user; };   // user: bytes in front of the video (messages, telemetry)
struct BlockResult { int block = 0, nsym = 0, words = 0, bits = 6;   /* bits per carrier: 6 = 64QAM, 4 = 16QAM, 2 = QPSK */ float evm = 0; bool ok = false; Record rec; };
struct ShotResult {
  bool sync = false; int layout = 0; float cp = 0, cfo = 0, score = 0; int shift = 0, r0 = 0, r1 = 0;
  double sym0 = 0;                 // position of burst symbol 0 (its prefix start), in 20 MS/s samples from the shot start
  float rms[2] = {0, 0};           // LA level per antenna (12-bit samples)
  float kurt = 0;                  // 1.38 = 64QAM, 1.32 = 16QAM (plus noise)
  std::vector<BlockResult> blocks;
};

class Decoder {
public:
  explicit Decoder(const Tables &t) : T(t) {
    for (int i = 0; i < NC; i++) K[i] = i < 864 ? i - 864 : i - 863;
    for (int l = 0; l < 2; l++) for (int r = 0; r < ROWS; r++) {
      // Two pilot layouts, l = 0 one antenna, 1 two antennas. Every 9th carrier is a pilot and the comb moves from row to row. All the numbers here (8,
      // 3, 6,
      // 1903, 682, 1364, 231 from row 32 on, 1758) are fitted to recordings until every pilot and every data sign agreed [M]; what the VTX calls them is
      // not
      // known.
      const int pr = r / 2, c = (l ? 8 + 3 * pr : 8 + 6 * r) % 9; int n = 0, d = 0;
      const int ph = (l && (r & 1) ? 1903 + (1364 * (pr - 1) + 3 * 1364) / 3 - 1364 - (pr % 3 == 1) : 1903 + 682 * r / 3) + (r >= 32 ? 231 : 0);
      for (int i = 0; i < NC; i++) {
        if (((K[i] % 9) + 9) % 9 == c) { pos[l][r][n] = i; sg[l][r][n] = T.P[(ph + n) % 2047] ? 1.f : -1.f; n++; }
        else { dat[l][r][d] = i; scr[l][r][d] = T.A[(((1758 + r % 32 - K[i]) % 2047) + 2047) % 2047] ? -1.f : 1.f; d++; }
      }
    }
    // 22.4 / 20 = 28 / 25. Kaiser window with 6.0 [G].
    // 28/25 polyphase resampler: windowed sinc, cut at 10 MHz
    for (int p = 0; p < 28; p++) {
      double s = 0;
      for (int k = 0; k < TAPS; k++) {
        const double x = k - (TAPS / 2 - 1) - p / 28.0, w = x / (TAPS / 2.0);
        const double kb = std::abs(w) < 1 ? bessel0(6.0 * std::sqrt(1 - w * w)) / bessel0(6.0) : 0;
        h[p][k] = float((std::abs(x) < 1e-9 ? 1 : std::sin(M_PI * x) / (M_PI * x)) * kb); s += h[p][k];
      }
      for (auto &v : h[p]) v /= float(s);
      s = 0; for (int k = 0; k < STAPS; k++) { const double x = k - (STAPS / 2 - 1) - p / 28.0, w = x / (STAPS / 2.0), kb = std::abs(w) < 1 ? bessel0(5.0 * std::sqrt(1 - w * w)) / bessel0(5.0) : 0; hs[p][k] = float((std::abs(x) < 1e-9 ? 1 : std::sin(M_PI * x) / (M_PI * x)) * kb); s += hs[p][k]; } for (auto &v : hs[p]) v /= float(s);
    }
    // 9 pilots, second order [G]: the channel is smooth over 81 carriers.
    // local quadratic fit over 9 pilots (value at the pilot itself), with one-sided windows at the ends
    for (int i = 0; i < NP; i++) {
      const int lo = std::min(std::max(i - 4, 0), NP - 9); double S[5] = {0};
      for (int k = 0; k < 9; k++) { double x = lo + k - i, q = 1; for (double &v : S) { v += q; q *= x; } }
      const double d = S[0] * (S[2] * S[4] - S[3] * S[3]) - S[1] * (S[1] * S[4] - S[3] * S[2]) + S[2] * (S[1] * S[3] - S[2] * S[2]);
      const double a = (S[2] * S[4] - S[3] * S[3]) / d, b = -(S[1] * S[4] - S[2] * S[3]) / d, c = (S[1] * S[3] - S[2] * S[2]) / d;
      sglo[i] = lo;
      for (int k = 0; k < 9; k++) { double x = lo + k - i; sgc[i][k] = float(a + b * x + c * x * x); }
    }
    mt = T.start.size() - 1;
    // 5185, 768 and the order inside: from the 64QAM table, then tested on QPSK and 16QAM recordings, which came out right [M].
    // Bit order of the other two modulations: the same rule that gives the 64QAM table (tone s of the block sits at 5185 s mod 18432; one 768-entry order inside each codeword), taken out of that table.
    std::vector<int> ord(2304); { std::vector<int> at(110592); for (int w = 0; w < 48; w++) for (int j = 0; j < 2304; j++) at[T.gather[size_t(w) * 2304 + j]] = ((w + 20) % 48) * 2304 + j; for (int i = 0; i < 2304; i++) ord[i] = at[place(i, 6)] % 2304; }
    for (int m : {2, 4}) { auto &g = gat[m / 2 - 1]; g.resize(size_t(8 * m) * 2304); for (int w = 0; w < 8 * m; w++) for (int i = 0; i < 2304; i++) g[size_t(w) * 2304 + ord[i]] = place(w * 2304 + i, m); }
  }
  Decoder(const Decoder &) = delete;

  int bits_hint = 6;     // modulation tried first (bits per carrier); the others follow when it fails
  // 8 of 12 [M]: enough for the rate 1/2 code, and as many as a capture holds of its second block.
  int need = 8;          // symbols of 12 needed to try a block
  int hole0 = 0, hole1 = 0, margin = 12; // LOCAL: samples hole0 up to hole1 of the shot were not captured: only the symbols they touch are left out
  int mix20 = 0;         // e.g. 9 when tuned to 5830 for 5839 (the capture folds, 18.9 MHz of video fits in 20)
  int layout = -1, two = 0, one = 0;  // 0 one antenna, 1 two antennas, -1 find out; shots seen in each
  int lock_shift = 999;  // known integer carrier shift (+-1 is searched); 999: search all

  // LOCAL: a strong signal is read from one antenna with one round of the equaliser, about a quarter of the work; whatever fails is read again with everything.
  bool fast = false, hurry = false, light = false; uint64_t nfast = 0, nfull = 0;
  ShotResult shot(const uint64_t *w, int n) {
    if (fast && lock_shift != 999 && misses < 8 && rest == 0) {
      const auto keep = std::make_tuple(misses, last_l, carrier, bits_hint, two, one); const int eq = EQ; float lv[2] = {0, 0};
      for (int i = 0; i < n; i += 37) for (int a = 0; a < 2; a++) { const uint64_t v = w[i] >> (a ? 32 : 0); auto sx = [](uint64_t q) { return float(int32_t(uint32_t(q & 4095) << 20) >> 20); }; lv[a] += sx(v) * sx(v) + sx(v >> 12) * sx(v >> 12); }
      if (ant < 0 || lv[1 - ant] > 2 * lv[ant]) ant = lv[1] > lv[0]; /* the stronger one, at once when the other fades */ q0 = ant; q1 = ant + 1; EQ = 1; light = true; ShotResult R = read(w, n); q0 = 0; q1 = 2; EQ = eq; light = false; bool ok = false; for (auto &b : R.blocks) ok |= b.ok;
      if (ok) { nfast++; bad1 = 0; R.rms[1 - ant] = float(R.rms[ant] * std::sqrt(lv[1 - ant] / std::max(lv[ant], 1.f))); return R; }
      if (hurry) return R; /* behind already: no second try */ std::tie(misses, last_l, carrier, bits_hint, two, one) = keep; nfull++; ShotResult F = read(w, n); ok = false; for (auto &b : F.blocks) ok |= b.ok;
      if (ok && ++bad1 >= 2) { ant = 1 - ant; if (bad1 >= 6) { rest = 100; bad1 = 0; } } // this antenna alone was not enough: the other one, or both for a while
      near(F); if (!ok) rest = std::max(rest, 6); // too weak for the quick way: the next ones go straight to the full one
      return F;
    }
    if (rest > 0) rest--; nfull++; ShotResult F = read(w, n); near(F); return F;
  }
  // Close to the limit of the quick way it fails too often to be worth its time: the next blocks go straight to the full one.
  void near(const ShotResult &R) { for (auto &b : R.blocks) if (b.ok && b.evm > (b.bits == 2 ? -6.f : b.bits == 4 ? -11.5f : -18.f)) rest = std::max(rest, 6); }
  bool together = true; int sure = -1; /* the layout of this link, once read */ uint64_t ndeep = 0; int fails = 0; // together: one channel for all symbols of a block (one-antenna layout), for weak signals; fails: blocks in a row that could not be read
  int q0 = 0, q1 = 2, ant = -1, bad1 = 0, rest = 0; // antennas read now: q0 up to q1
  ShotResult read(const uint64_t *w, int n) {
    ShotResult R; resample(w, n, R.rms);
    const int m = int(x[q0].size()), slots = (m - N - CP + 1) / L * L;
    if (slots < 3 * L) return R;
    // Products folded over the symbol first, then one circular moving sum.
    // prefix correlation folded over the symbol
    std::vector<std::complex<double>> cs(m - N + 1); std::vector<double> es(m - N + 1);
    for (int i = 0; i < m - N; i++) {
      cf c = 0; float e = 0;
      for (int a = q0; a < q1; a++) { const cf p = x[a][i], q = x[a][i + N]; c += p * std::conj(q); e += .5f * (std::norm(p) + std::norm(q)); }
      cs[i + 1] = cs[i] + std::complex<double>(c); es[i + 1] = es[i] + e;
    }
    double best = 0; int t0 = 0; std::complex<double> bc;
    for (int i = 0; i < L; i++) {
      std::complex<double> c = 0; double e = 0;
      for (int j = i; j < slots; j += L) { c += cs[j + CP] - cs[j]; e += es[j + CP] - es[j]; }
      const double s = std::abs(c) / std::max(e, 1e-30); if (s > best) { best = s; t0 = i; bc = c; }
    }
    R.cp = float(best); if (best < (lock_shift != 999 && !light ? .12 : .35)) return R; /* a known link is looked for in weak signals too */
    const double cfo = -std::arg(bc) * FS / (2 * M_PI * N), st = -2 * M_PI * cfo / FS;
    for (int a = q0; a < q1; a++) { auto &v = x[a]; std::complex<double> ph = 1, d = std::polar(1.0, st); for (int i = 0; i < m; i++) { v[i] *= cf(ph); ph *= d; if ((i & 1023) == 0) ph /= std::abs(ph); } }
    Y.clear(); std::vector<int> sym;
    // A symbol is taken only if it lies in the capture whole. G samples inside the prefix: room for a start that is a little late, and for echoes [G].
    for (int j = -1; j <= m / L; j++) {
      const int a = t0 + j * L, b = a + L, s0 = std::max(std::min(a + CP - G, m - N), 0); int s = s0;
      if (hole1 > hole0) { const int h0 = (hole0 - margin) * 28 / 25, h1 = (hole1 + margin) * 28 / 25; if (s < h1 && s + N > h0) s = h0 - N; if (s < a + G && h1 <= a + CP - G) s = s0; } // the prefix leaves room to read a symbol a little earlier
      if (s < 0 || s < a + G || s + N > b || s + N > m) continue;
      if (hole1 > hole0 && s < (hole1 + margin) * 28 / 25 && s + N > (hole0 - margin) * 28 / 25) continue;
      sym.push_back(j); Y.emplace_back();
      for (int q = q0; q < q1; q++) {
        fft.run(&x[q][s], fo); const cf *o = fo;
        const int sh = s - a - CP;
        // bin f gets exp(j r f) with f = 0..N-1; r*N is a multiple of 2 pi, so signed f is the same
        auto &yo = Y.back()[q]; for (int f = 0, t = 0; f < N; f++) { const float c = tw[t].real(), z = tw[t].imag(), a_ = o[f].real(), b_ = o[f].imag(); yo[f] = cf(a_ * c - b_ * z, a_ * z + b_ * c); t = (t + sh) & (N - 1); }
      }
    }
    const int ns = int(sym.size()); if (ns < 4) return R;
    struct Hyp { float s, p; int b, r, l; }; std::vector<Hyp> hy; float top = 0;
    // 8 misses: from then on nothing learned earlier is believed any more [G]. 1.5 carriers: a larger distance means the hint is from another lock.
    const bool quick = lock_shift != 999 && misses < 8;                        // known shift: look beside it only after misses
    // Between two steps the measured rest jumps from one side to the other. The whole step that goes with it follows from the carrier of the last good capture.
    const int at = quick && std::abs(carrier - lock_shift) < 1.5 ? int(std::lround(carrier - cfo * N / FS)) : lock_shift;
    // 18 carriers = 197 kHz: more than both crystals together should be off [G].
    const int b0 = lock_shift == 999 ? -18 : at - !quick, b1 = lock_shift == 999 ? 18 : at + !quick;
    std::vector<std::array<float, ROWS>> M(ns);
    for (int l = 0; l < 2; l++) for (int b = b0; b <= b1; b++) {
      if ((layout >= 0 && l != layout) || (quick && l != last_l) || (lock_shift != 999 && sure >= 0 && l != sure)) continue; l_ = l;
      for (int j = 0; j < ns; j++) for (int r = 0; r < ROWS; r++) {
        float nu = 0, de = 0;
        for (int q = q0; q < q1; q++) { // the pilots of each comb against their neighbour
          float vr[NP], vi[NP], ar = 0, ai = 0; const auto &yy = Y[j][q]; const int *po = pos[l_][r]; const float *sn = sg[l_][r];
          for (int k = 0; k < NP; k++) { const cf v = yy[bin(K[po[k]] + b)]; vr[k] = v.real() * sn[k]; vi[k] = v.imag() * sn[k]; }
          for (int k = 0; k < NP; k++) de += vr[k] * vr[k] + vi[k] * vi[k];
          for (int k = 2; k < NP; k++) { ar += vr[k] * vr[k - 2] + vi[k] * vi[k - 2]; ai += vi[k] * vr[k - 2] - vr[k] * vi[k - 2]; }
          nu += std::sqrt(ar * ar + ai * ai);
        }
        M[j][r] = nu / std::max(de, 1e-30f);
      }
      float pw = 0;   // band edges only: the VTX leaks carrier at its centre
      for (int j = 0; j < ns; j++) for (int q = q0; q < q1; q++) for (int i = 0; i < NC; i = i == 39 ? NC - 40 : i + 1) pw +=   std::norm(Y[j][q][bin(K[i] + b)]);
      for (int r0 = -sym[ns - 1] + sym[0] + 3; r0 < ROWS - 3; r0++) {
        float s = 0; int cnt = 0;
        // .15: a little above what a wrong row gives, so that long wrong overlaps do not win by length [G].
        for (int j = 0; j < ns; j++) { const int r = r0 + sym[j] - sym[0]; if (r >= 0 && r < ROWS) { s += M[j][r] - .15f; cnt++; } }
        if (cnt >= 4) { hy.push_back({s, pw, b, r0, l}); top = std::max(top, s); }
      }
    }
    // 1.5 [G].
    if (top < 1.5f) { misses++; return R; }
    // Among nearly equal ones the strongest band edges win: a shift by one pilot distance looks right to the pilots, but then one edge of the band is
    // empty.
    const Hyp *h = nullptr; for (auto &q : hy) if (q.s > .9f * top && (!h || q.p > h->p)) h = &q;
    if (!h) { misses++; return R; }
    for (auto &q : hy) if (q.p > .98f * h->p && q.s > h->s) h = &q;    // same shift: the better layout
    l_ = h->l; (l_ ? two : one)++; R.layout = l_;
    R.sync = true; R.score = h->s / ns; R.shift = h->b; R.cfo = float(cfo + h->b * FS / N);
    R.r0 = std::max(h->r, 0); R.r1 = std::min(h->r + sym[ns - 1] - sym[0], ROWS - 1);
    R.sym0 = (t0 + double(sym[0] - h->r) * L) * 25 / 28;
    float kn = 0; int kc = 0;
    // Rows 0 and 1 are the header, then four blocks of 12.
    for (int g = 0; g < 4; g++) {
      int cnt = 0; for (int j = 0; j < ns; j++) { const int r = h->r + sym[j] - sym[0]; cnt += r >= 2 && r < ROWS && (r - 2) / 12 == g; }
      if (cnt < (hole1 > hole0 ? std::min(need, 7) : need)) continue;
      BlockResult best; best.block = g; best.nsym = cnt; best.bits = bits_hint; bool any = false;
      sides(h->b, sym, h->r, g); const bool deep_ = together && !light && (l_ == 0 || side >= 0); if (deep_) { deep(h->b, h->r, g, sym, bits_hint, best); any = true; ndeep++; kc += cnt; }
      const int tries = light ? 1 : sure < 0 ? (fails++ % 4 == 0 ? 3 : deep_ ? 0 : 1) : misses >= 3 && fails++ % 16 == 0 ? 3 : deep_ ? 0 : 1; // deep_: another modulation only now and then, it costs three times the work
      for (int t = 0; t < tries && !best.ok; t++) {
        const int m = t == 0 ? bits_hint : t == 1 ? (bits_hint == 6 ? 4 : 6) : (bits_hint == 2 ? 4 : 2); if (any && best.words) break;   // some codewords were right: the modulation is, the block is just damaged
        BlockResult B; B.block = g; B.nsym = cnt; B.bits = m; llr.assign(size_t(12) * ND * m, 0.f); float ev = 0, kb = 0;
        for (int j = 0; j < ns; j++) {
          const int r = h->r + sym[j] - sym[0]; if (r < 2 || r >= ROWS || (r - 2) / 12 != g) continue;
          float ku; const float nv = m == 6 ? equalise<6>(j, r, h->b, ku) : m == 4 ? equalise<4>(j, r, h->b, ku) : equalise<2>(j, r, h->b, ku); ev += nv; kb += ku;
          int row = (r - 2) % 12;
          if (par >= 0) { const int k = (r - 2) / 2, port = (K[pos[l_][r][par]] & 1), a = k % 3 == 1 ? 1 : -1;   // port = parity of the carrier number
            if (r & 1) { const float sn = float(port ? -a : a); for (auto &v : s) v = std::conj(v) * sn; }
            row = (2 * k + (((5 >> (k % 3)) & 1) ^ port)) % 12; }
          if (sink) std::copy(s, s + ND, sink + size_t(row) * ND);
          float *o = &llr[size_t(row) * ND * m]; m == 6 ? demap<6>(o) : m == 4 ? demap<4>(o) : demap<2>(o);
        }
        // Kurtosis only from the first try, the others would count a symbol twice.
        if (!any) { kn += kb; kc += cnt; }
        B.evm = 10 * std::log10(ev / cnt); ldpc(B); if (B.words == 8 * m) record(B);
        if (!any || B.words > best.words) best = std::move(B); any = true;
      }
      if (best.ok) bits_hint = best.bits;
      BlockResult &B = best;
      R.blocks.push_back(std::move(B));
    }
    if (kc) R.kurt = kn / kc;
    bool good = false; for (auto &b : R.blocks) good |= b.ok; if (good) { misses = 0; fails = 0; last_l = sure = l_; carrier = double(R.cfo) * N / FS; } else if (++misses > 2000) sure = -1;
    return R;
  }

private:
  static constexpr int TAPS = 96, STAPS = 32, G = 16, EMAX = 7, VW = 16;
public:
  cf *sink = nullptr;    // tests: 12 x 1536 equalised points of the last block
  // ITER 25 [G], most blocks need 1 or 2 [M]. 20 as mean size of a soft bit: other values were no better [M]. 63: two of them still fit into 8 bits.
  int EQ = 2, ITER = 25; float QMEAN = 20; int QCAP = 63, MCAP = 63;   // rounds; size of the 8-bit values
private:
  static constexpr double FS = 22.4e6;
  const Tables &T; int K[NC], pos[2][ROWS][NP], dat[2][ROWS][ND]; float sg[2][ROWS][NP], scr[2][ROWS][ND]; int l_ = 0;   // l_: layout in use
  float h[28][TAPS], hs[28][STAPS]; int sglo[NP]; float sgc[NP][9]; int mt;
  std::vector<cf> x[2]; std::vector<std::array<std::array<cf, N>, 2>> Y;
  Fft2048 fft; cf fo[N]; const std::vector<cf> tw = [] { std::vector<cf> t(N); for (int i = 0; i < N; i++) t[i] = cf(std::polar(1.0, -2 * M_PI * i / N)); return t; }();
  double carrier = 1e9;  // of the last good capture, in carrier steps
  int misses = 99, last_l = 1;
  int par = -1;   // active pilot comb of the row just equalised, -1 = both (one-antenna layout)
  float nl[ND]; cf s[ND]; std::vector<float> llr = std::vector<float>(12 * ND * 6); uint8_t bits[48][2304]; std::vector<int> gat[2];
  // 5185: see the constructor.
  static int place(int i, int m) { const int n = int(5185L * (i / m) % 18432); return (n / 1536 * 1536 + 1535 - n % 1536) * m + m - 1 - i % m; }
  static int bin(int k) { return k & (N - 1); }

  void resample(const uint64_t *w, int n, float *rms) {
    n = n / 25 * 25; std::vector<float> re(n + TAPS * 2), im(n + TAPS * 2);
    for (int a = q0; a < q1; a++) {
      const int li = a ? 44 : 0, lq = a ? 32 : 12; double mr = 0, mi = 0;
      auto sx = [](uint64_t v) { return float(int32_t(uint32_t(v & 4095) << 20) >> 20); };
      for (int i = 0; i < n; i++) { re[TAPS + i] = sx(w[i] >> li); im[TAPS + i] = sx(w[i] >> lq); mr += re[TAPS + i]; mi += im[TAPS + i]; }
      // The mean goes first: the chip's own offset lies inside the video when it is tuned beside it. 20: a shift by whole MHz repeats after 20 samples.
      mr /= n; mi /= n; double e = 0; cf rot[20]; for (int i = 0; i < 20; i++) rot[i] = cf(std::polar(1.0, -2 * M_PI * ((mix20 * i) % 20) / 20));
      for (int i = 0; i < n; i++) { re[TAPS + i] -= float(mr); im[TAPS + i] -= float(mi); e += re[TAPS + i] * re[TAPS + i] + im[TAPS + i] * im[TAPS + i]; if (mix20) { const cf t = cf(re[TAPS + i], im[TAPS + i]) * rot[i % 20]; re[TAPS + i] = t.real(); im[TAPS + i] = t.imag(); } }
      rms[a] = float(std::sqrt(e / n)); const float gn = float(1 / std::sqrt(std::max(e / n, 1e-12))); const int m = n / 25 * 28; x[a].resize(m);
      if (light || fast) for (int o = 0; o < m; o++) {
        const int num = o * 25, i = num / 28; const float *c = hs[num % 28], *r = &re[TAPS + i - (STAPS / 2 - 1)], *q = &im[TAPS + i - (STAPS / 2 - 1)]; float sr = 0, si = 0;
        for (int k = 0; k < STAPS; k++) { sr += c[k] * r[k]; si += c[k] * q[k]; }
        x[a][o] = cf(sr * gn, si * gn);
      } else for (int o = 0; o < m; o++) {
        const int num = o * 25, i = num / 28; const float *c = h[num % 28], *r = &re[TAPS + i - (TAPS / 2 - 1)], *q = &im[TAPS + i - (TAPS / 2 - 1)]; float sr = 0, si = 0;
        for (int k = 0; k < TAPS; k++) { sr += c[k] * r[k]; si += c[k] * q[k]; }
        x[a][o] = cf(sr * gn, si * gn);
      }
    }
  }
// Scale of each modulation for power 1: sqrt(42), sqrt(10), sqrt(2).
template <int M> static float slice1(float v) { constexpr float A = M == 6 ? 6.4807407f : M == 4 ? 3.1622777f : 1.4142136f; constexpr int H = (1 << M / 2) - 1; const float q = std::clamp(std::round((v * A + H) * .5f), 0.f, float(H)); return (2 * q - H) / A; }

  // 25 carriers = 273 kHz [G].
  // Moving average of num/den over 25 carriers with repeated ends.
  static void smooth(const cf *num, const float *den, cf *o) {
    constexpr int W = 12; double ar = 0, ai = 0, b = 0; auto at = [](int i) { return std::clamp(i, 0, NC - 1); };
    for (int i = -W; i <= W; i++) { ar += num[at(i)].real(); ai += num[at(i)].imag(); b += den[at(i)]; }
    for (int i = 0; i < NC; i++) { const double ib = 1 / b; const cf p = num[at(i + W + 1)], m = num[at(i - W)]; o[i] = cf(float(ar * ib), float(ai * ib)); ar += double(p.real()) - m.real(); ai += double(p.imag()) - m.imag(); b += den[at(i + W + 1)] - den[at(i - W)]; }
  }
  void chan(const cf *y, const cf *ref, const float *rp, cf *H) {
    cf t[NC], d[NC]; for (int i = 0; i < NC; i++) t[i] = y[i] * std::conj(ref[i]);
    smooth(t, rp, H); for (int i = 0; i < NC; i++) t[i] = (y[i] - H[i] * ref[i]) * std::conj(ref[i]);
    smooth(t, rp, d); for (int i = 0; i < NC; i++) H[i] += d[i];
  }
  // LOCAL: in the two-antenna layout the pilots change sides from symbol to symbol. Which way round is decided once for the block, from all its symbols: symbol by symbol that fails below about 10 dB, whatever the modulation.
  int swapped = 0; // the modulation found instead of the one tried, in this block
  int side = -1; // comb of the even rows, -1 unknown
  void sides(int b, const std::vector<int> &sym, int r0, int g) {
    double d = 0, t = 0; side = -1; if (!l_) return;
    for (size_t j = 0; j < sym.size(); j++) { const int r = r0 + sym[j] - sym[0]; if (r < 2 || r >= ROWS || (r - 2) / 12 != g) continue; for (int q = q0; q < q1; q++) { std::vector<float> h[2]; for (int k = 0; k < NP; k++) { const int c = K[pos[l_][r][k]]; if (std::abs(c) > 12) h[k & 1].push_back(std::norm(Y[j][q][bin(c + b)])); } double m[2]; for (int c = 0; c < 2; c++) { std::nth_element(h[c].begin(), h[c].begin() + h[c].size() / 2, h[c].end()); m[c] = h[c][h[c].size() / 2]; } d += (r & 1 ? -1 : 1) * (m[1] - m[0]); t += m[0] + m[1]; } }
    if (t > 0 && std::abs(d) > .04 * t) side = d > 0;
  }
  // Pilot-aided start, then decision-directed channel + common inter-carrier leakage. Leaves s[]; returns the error power.
  template <int M> float equalise(int j, int r, int b, float &ku) {
    int vote[2] = {0, 0};   // neighbouring pilots: does one comb clearly dominate? (votes: the DC spike of the receiver must not decide)
    for (int k = 0; k + 1 < NP; k += 2) { double p[2] = {0, 0}; for (int q = q0; q < q1; q++) for (int h = 0; h < 2; h++) p[h] += std::norm(Y[j][q][bin(K[pos[l_][r][k + h]] + b)]);
      if (p[0] > 5 * p[1]) vote[0]++; if (p[1] > 5 * p[0]) vote[1]++; }
    par = std::max(vote[0], vote[1]) > NP / 2 * .6 ? int(vote[1] > vote[0]) : -1;
    if (!l_) par = -1; else if (side >= 0 && std::max(vote[0], vote[1]) < NP / 2 * .9) par = r & 1 ? 1 - side : side;
    cf z[2][NC], H[NC]; cf num[NC]; float den[NC]; std::fill(num, num + NC, cf(0)); std::fill(den, den + NC, 0.f);
    for (int q = q0; q < q1; q++) {
      for (int i = 0; i < NC; i++) z[q][i] = Y[j][q][bin(K[i] + b)];
      cf v[NP], f[NP], acc = 0; for (int k = 0; k < NP; k++) { v[k] = z[q][pos[l_][r][k]] * sg[l_][r][k]; if (k > 1) acc += v[k] * std::conj(v[k - 2]); }
      const float sl = std::arg(acc) / 18; { std::complex<double> ph = std::polar(1.0, -double(sl) * K[0]); const std::complex<double> d1 = std::polar(1.0, -double(sl)); for (int i = 0; i < NC; i++) { z[q][i] *= cf(ph); ph *= d1; if (i + 1 < NC && K[i + 1] != K[i] + 1) ph *= d1; } }
      for (int k = 0; k < NP; k++) v[k] = z[q][pos[l_][r][k]] * sg[l_][r][k];
      // nv: noise = what the fit leaves over.
      float nv = 1e-9f; const int st = par < 0 ? 1 : 2, n = NP / st, o = par < 0 ? 0 : par;    // pilots o, o+st, ...
      for (int k = 0; k < n; k++) { cf t = 0; for (int c = 0; c < 9; c++) t += v[o + st * (std::min(std::max(k - 4, 0), n - 9) + c)] * sgc[k < n - 5 ? k : NP - n + k][c]; f[k] = t; nv += std::norm(v[o + st * k] - t) / n; }
      const int k0 = K[pos[l_][r][o]];
      // Channel: straight lines between the pilots, flat outside.
      for (int i = 0; i < NC; i++) { const float u = (K[i] - k0) / (9.f * st); const int c = std::clamp(int(std::floor(u)), 0, n - 2); const float a = std::clamp(u - c, 0.f, 1.f); H[i] = f[c] * (1 - a) + f[c + 1] * a; num[i] += std::conj(H[i]) * z[q][i] / nv; den[i] += std::norm(H[i]) / nv; }
    }
    double p2 = 0, p4 = 0;
    for (int d = 0; d < ND; d++) { const int i = dat[l_][r][d]; s[d] = num[i] / den[i] * scr[l_][r][d]; const double p = std::norm(s[d]); p2 += p; p4 += p * p; }
    // Kurtosis of the points: 1.38 for 64QAM, 1.32 for 16QAM, 1 for QPSK (calculated); noise pulls it towards 2.
    ku = float(p4 / ND / (p2 / ND * p2 / ND));
    cf ref[NC], xx[NC], y[NC]; float rp[NC]; for (int k = 0; k < NP; k++) ref[pos[l_][r][k]] = par >= 0 && (k & 1) != par ? 0.f : sg[l_][r][k];
    for (int it = 0; it < EQ; it++) {
      for (int d = 0; d < ND; d++) ref[dat[l_][r][d]] = cf(slice1<M>(s[d].real()), slice1<M>(s[d].imag())) * scr[l_][r][d];
      for (int i = 0; i < NC; i++) { rp[i] = std::norm(ref[i]); num[i] = 0; den[i] = 0; }
      for (int q = q0; q < q1; q++) {
        if (light) { chan(z[q], ref, rp, H); float nv = 1e-9f; for (int i = 0; i < NC; i++) nv += std::norm(z[q][i] - H[i] * ref[i]) / NC; for (int i = 0; i < NC; i++) { num[i] += std::conj(H[i]) * z[q][i] / nv; den[i] += std::norm(H[i]) / nv; } continue; }
        chan(z[q], ref, rp, H); for (int i = 0; i < NC; i++) xx[i] = H[i] * ref[i];
        // Four neighbours [G]: a carrier that is not steady smears mostly into those next to it.
        static const int D[4] = {-2, -1, 1, 2}; float Ar[4][5] = {}, Ai[4][5] = {}; std::complex<double> A[4][5];
        float ur[5][NC], ui[5][NC];                                            // the four neighbours of each carrier, and the error
        for (int a = 0; a < 4; a++) for (int i = 0; i < NC; i++) { const int k = i - D[a]; const cf v = xx[k < 0 ? k + NC : k >= NC ? k - NC : k]; ur[a][i] = v.real(); ui[a][i] = v.imag(); }
        for (int i = 0; i < NC; i++) { ur[4][i] = z[q][i].real() - xx[i].real(); ui[4][i] = z[q][i].imag() - xx[i].imag(); }
        for (int a = 0; a < 4; a++) for (int c = a; c < 5; c++) { float sr = 0, si = 0; for (int i = 0; i < NC; i++) { sr += ur[a][i] * ur[c][i] + ui[a][i] * ui[c][i]; si += ur[a][i] * ui[c][i] - ui[a][i] * ur[c][i]; } Ar[a][c] = sr; Ai[a][c] = si; if (c < 4) { Ar[c][a] = sr; Ai[c][a] = -si; } }
        for (int a = 0; a < 4; a++) for (int c = 0; c < 5; c++) A[a][c] = {Ar[a][c], Ai[a][c]};
        // Gauss elimination without a pivot search: the matrix is positive definite.
        for (int a = 0; a < 4; a++) { A[a][a] += 1e-9; const auto pv = A[a][a]; for (auto &v : A[a]) v /= pv; for (int c = 0; c < 4; c++) if (c != a) { const auto f = A[c][a]; for (int k = 0; k < 5; k++) A[c][k] -= f * A[a][k]; } }
        for (int a = 0; a < 4; a++) { const float cr = float(A[a][4].real()), ci = float(A[a][4].imag()); for (int i = 0; i < NC; i++) { ur[4][i] -= cr * ur[a][i] - ci * ui[a][i]; ui[4][i] -= cr * ui[a][i] + ci * ur[a][i]; } }
        for (int i = 0; i < NC; i++) y[i] = xx[i] + cf(ur[4][i], ui[4][i]);
        chan(y, ref, rp, H); float nv = 1e-9f; for (int i = 0; i < NC; i++) nv += std::norm(y[i] - H[i] * ref[i]) / NC;
        for (int i = 0; i < NC; i++) { num[i] += std::conj(H[i]) * y[i] / nv; den[i] += std::norm(H[i]) / nv; }
      }
      for (int d = 0; d < ND; d++) { const int i = dat[l_][r][d]; s[d] = num[i] / den[i] * scr[l_][r][d]; }
    }
    // error power per carrier: local average of the decision error, at least what the channel estimate implies
    float er[ND]; double e = 0; for (int d = 0; d < ND; d++) { er[d] = std::min(std::norm(s[d] - cf(slice1<M>(s[d].real()), slice1<M>(s[d].imag()))), 1.f); }
    // .69 = ln 2: the median of an exponential distribution divided by its mean.
    std::vector<float> so(er, er + ND); std::nth_element(so.begin(), so.begin() + ND / 2, so.end()); e = so[ND / 2] / .69;    // median, so a few dead carriers do not count
    constexpr int W = 12; double a = 0; for (int d = -W; d <= W; d++) a += er[std::clamp(d, 0, ND - 1)];
    // 2e-4 = -37 dB: no carrier is ever believed more than that [G].
    for (int d = 0; d < ND; d++) { nl[d] = std::max({float(a / (2 * W + 1)), 1 / den[dat[l_][r][d]], 2e-4f}); a += er[std::min(d + W + 1, ND - 1)] - er[std::max(d - W, 0)]; }
    return float(e);
  }
  // LOCAL: all symbols of a block at once. The channel hardly changes in 1.2 ms, so one estimate serves them all (each symbol keeps its own phase and delay), refined with soft decisions: about 2 dB better than symbol by symbol, and cheaper.
  std::vector<cf> dz, dr; std::vector<float> dp;
  // Bit trick: the whole part goes into the exponent of the float, the rest is a fitted cubic. 1.4427 = 1 / ln 2.
  static float fexp(float x) { x = std::max(x, -80.f) * 1.44269504f; const float f = std::floor(x), t = x - f; union { int32_t i; float v; } u; u.i = (int32_t(f) + 127) << 23; return u.v * (1 + t * (.6951f + t * (.2262f + t * .0790f))); } // within 0.02 %
  template <int M> static inline void soft(cf v, float nv, cf &x, float &p) { // expected point and power, given the point and its noise
    constexpr int Q = 1 << M / 2; constexpr float A = M == 6 ? 6.4807407f : M == 4 ? 3.1622777f : 1.4142136f; float o[2], pw = 0;
    for (int c = 0; c < 2; c++) { const float u = c ? v.imag() : v.real(); float e[Q], mn = 1e30f, w = 0, m = 0, q = 0; for (int l = 0; l < Q; l++) { const float t = u - (2 * l - (Q - 1)) / A; e[l] = t * t / nv; mn = std::min(mn, e[l]); }
      for (int l = 0; l < Q; l++) { const float a = (2 * l - (Q - 1)) / A, k = fexp(mn - e[l]); w += k; m += k * a; q += k * a * a; } o[c] = m / w; pw += q / w; }
    x = cf(o[0], o[1]); p = pw;
  }
  __attribute__((noinline, cold)) void deep(int b, int r0, int g, const std::vector<int> &sym, int m, BlockResult &B) {
    std::vector<int> js, rs; for (size_t j = 0; j < sym.size(); j++) { const int r = r0 + sym[j] - sym[0]; if (r >= 2 && r < ROWS && (r - 2) / 12 == g) { js.push_back(int(j)); rs.push_back(r); } }
    // -8, -4.2 and .3 dB: above such an error the rate 1/2 code fails; where these three numbers come from is not written down [G].
    swapped = 0; again: B.bits = m; llr.assign(size_t(12) * ND * m, 0.f); float ev = 0; m == 6 ? deepeq<6>(b, js, rs, ev) : m == 4 ? deepeq<4>(b, js, rs, ev) : deepeq<2>(b, js, rs, ev); if (swapped && swapped != m) { m = swapped; goto again; } B.evm = 10 * std::log10(std::max(ev, 1e-9f)); par = -1; if (B.evm > (m == 6 ? -8.f : m == 4 ? -4.2f : .3f)) return; /* no code reads that: spare the work */ ldpc(B); if (B.words == 8 * m) record(B);
  }
  template <int M> __attribute__((noinline)) void deepeq(int b, const std::vector<int> &js, const std::vector<int> &rs, float &ev) {
    const int n = int(js.size()), nq = q1 - q0; const int st = l_ ? 2 : 1; std::vector<int> of(n, 0), pt(n, 0); for (int j = 0; j < n; j++) if (l_) { of[j] = rs[j] & 1 ? 1 - side : side; pt[j] = K[pos[l_][rs[j]][of[j]]] & 1; } /* of: first pilot sent; pt: the transmitting antenna */ dz.resize(size_t(2) * n * NC); dr.resize(size_t(n) * NC); dp.resize(size_t(n) * NC); auto Z = [&](int q, int j) { return &dz[size_t(q * n + j) * NC]; };
    // the delay, one for all symbols for now, from the pilots of all of them
    std::vector<double> sl(n); { std::vector<std::complex<double>> ac(n); std::complex<double> all = 0;
      for (int j = 0; j < n; j++) { for (int q = 0; q < nq; q++) { cf p1 = 0, p2 = 0; std::complex<double> t = 0; for (int k = of[j], c = 0; k < NP; k += st, c++) { const cf v = Y[js[j]][q0 + q][bin(K[pos[l_][rs[j]][k]] + b)] * sg[l_][rs[j]][k]; const cf old = l_ ? p1 : p2; if (c >= 3 - st) t += std::complex<double>(v * std::conj(old)); p2 = p1; p1 = v; } ac[j] += t; } all += ac[j]; }
      for (int j = 0; j < n; j++) sl[j] = std::arg(all) / 18; }
    for (int j = 0; j < n; j++) for (int q = 0; q < nq; q++) { cf *z = Z(q, j); const auto &y = Y[js[j]][q0 + q]; std::complex<double> ph = std::polar(1.0, -sl[j] * K[0]); const std::complex<double> d1 = std::polar(1.0, -sl[j]); for (int i = 0; i < NC; i++) { z[i] = y[bin(K[i] + b)] * cf(ph); ph *= d1; if (i + 1 < NC && K[i + 1] != K[i] + 1) ph *= d1; } }
    // start: the pilots alone
    std::fill(dr.begin(), dr.end(), cf(0)); std::fill(dp.begin(), dp.end(), 0.f); for (int j = 0; j < n; j++) for (int k = of[j]; k < NP; k += st) { dr[size_t(j) * NC + pos[l_][rs[j]][k]] = sg[l_][rs[j]][k]; dp[size_t(j) * NC + pos[l_][rs[j]][k]] = 1; }
    std::vector<cf> ph(size_t(2) * n, cf(1)); static thread_local cf Hp[2][2][NC], nu[NC]; const int npt = *std::max_element(pt.begin(), pt.end()) != *std::min_element(pt.begin(), pt.end()) ? 2 : 1; if (npt == 1) std::fill(pt.begin(), pt.end(), 0); static thread_local float de[NC], nv[2][NC], dn[NC];
    long cntk = 0; std::vector<cf> sy(size_t(n) * ND); std::vector<float> sn(size_t(n) * ND);
    // the phase of each symbol against the first ones, by its pilots: one after the other, each against the sum so far
    for (int q = 0; q < nq; q++) { std::vector<cf> sums[2]; sums[0].assign(NC / 9 + 2, cf(0)); sums[1] = sums[0]; bool had[2] = {false, false}; for (int j = 0; j < n; j++) { auto &sum = sums[pt[j]]; std::vector<cf> v(sum.size(), cf(0)); for (int k = of[j]; k < NP; k += st) { const int i = pos[l_][rs[j]][k]; v[size_t(i / (9 * st))] += Z(q, j)[i] * sg[l_][rs[j]][k]; } cf c = 0; if (had[pt[j]]) for (size_t t = 0; t < v.size(); t++) c += v[t] * std::conj(sum[t]); const cf u = std::abs(c) > 0 ? c / std::abs(c) : cf(1); ph[size_t(q * n + j)] = u; for (size_t t = 0; t < v.size(); t++) sum[t] += v[t] * std::conj(u); had[pt[j]] = true; } }
    std::vector<std::complex<double>> dl(n); float wq[2] = {1, 1};
    // Three rounds, with a shorter average each time as more points are known: 19, 13, 9 carriers [G].
    for (int it = 0; it < 3; it++) {
      std::fill(dl.begin(), dl.end(), std::complex<double>(0));
      const int W = it == 0 ? 9 : it == 1 ? 6 : 4;
      for (int pass = 0; pass < 2; pass++) {
        for (int q = 0; q < nq; q++) {
          for (int P = 0; P < npt; P++) { std::fill(nu, nu + NC, cf(0)); std::fill(de, de + NC, 0.f);
          for (int j = 0; j < n; j++) if (pt[j] == P) { const cf u = std::conj(ph[size_t(q * n + j)]); const cf *z = Z(q, j), *x = &dr[size_t(j) * NC]; const float *p = &dp[size_t(j) * NC]; for (int i = 0; i < NC; i++) { nu[i] += z[i] * std::conj(x[i]) * u; de[i] += p[i]; } }
          auto at = [](int i) { return std::clamp(i, 0, NC - 1); }; double d = 0; std::complex<double> A = 0; for (int i = -W; i <= W; i++) { A += std::complex<double>(nu[at(i)]); d += de[at(i)]; } for (int i = 0; i < NC; i++) { Hp[P][q][i] = cf(A / std::max(d, 1e-6)); A += std::complex<double>(nu[at(i + W + 1)] - nu[at(i - W)]); d += de[at(i + W + 1)] - de[at(i - W)]; } }
          if (pass) continue;
          for (int j = 0; j < n; j++) { // each symbol against the common channel: its phase, and its delay from the lower to the upper half of the band
            // Eight pieces of 216 carriers; pieces 4 apart are compared, half the band = 864 carriers.
            std::complex<double> c[8], t = 0; const cf *z = Z(q, j), *x = &dr[size_t(j) * NC]; for (int g = 0; g < 8; g++) { cf a = 0; for (int i = g * 216; i < g * 216 + 216; i++) a += z[i] * std::conj(Hp[pt[j]][q][i] * x[i]); c[g] = a; t += c[g]; }
            for (int g = 0; g < 4; g++) dl[j] += double(wq[q] * wq[q]) * c[g + 4] * std::conj(c[g]); if (std::abs(t) > 0) ph[size_t(q * n + j)] = cf(t / std::abs(t)); }
        }
        if (pass) break;
        double S = 0, Sx = 0, Sy = 0, Sxx = 0, Sxy = 0; for (int j = 0; j < n; j++) { const double y = std::arg(dl[j]), v = rs[j] - rs[0], w = std::abs(dl[j]); S += w; Sx += w * v; Sy += w * y; Sxx += w * v * v; Sxy += w * v * y; }
        // n > 5: with fewer symbols the slope over time is mostly noise [G].
        const double D = S * Sxx - Sx * Sx, k1 = D > 1e-9 && n > 5 ? (S * Sxy - Sx * Sy) / D : 0, mid = S > 0 ? Sx / S : 0; // a straight line over the block; its mean stays in the channel
        for (int j = 0; j < n; j++) { const double a = k1 * (rs[j] - rs[0] - mid) / 864; for (int q = 0; q < nq; q++) { cf *z = Z(q, j); std::complex<double> f = std::polar(1.0, -a * K[0]); const std::complex<double> d1 = std::polar(1.0, -a); for (int i = 0; i < NC; i++) { z[i] *= cf(f); f *= d1; } } }
      }
      for (int q = 0; q < nq; q++) {
        // noise by carrier: what is left, over all symbols and 65 carriers
        std::fill(dn, dn + NC, 0.f); std::vector<float> cn(NC, 0.f);
        for (int j = 0; j < n; j++) { const cf u = ph[size_t(q * n + j)], *z = Z(q, j), *x = &dr[size_t(j) * NC]; const float *p = &dp[size_t(j) * NC]; for (int i = 0; i < NC; i++) if (p[i] > 0) { const cf h_ = Hp[pt[j]][q][i] * u; dn[i] += std::norm(z[i]) - 2 * (std::conj(z[i]) * h_ * x[i]).real() + std::norm(h_) * p[i]; cn[i] += 1; } }
        // 65 carriers = .7 MHz [G]: narrow enough for a WiFi signal's edge.
        { const int V = 32; double a = 0, c = 0; auto at = [](int i) { return std::clamp(i, 0, NC - 1); }; for (int i = -V; i <= V; i++) { a += dn[at(i)]; c += cn[at(i)]; } for (int i = 0; i < NC; i++) { nv[q][i] = float(std::max(a / std::max(c, 1.), 1e-7)); a += dn[at(i + V + 1)] - dn[at(i - V)]; c += cn[at(i + V + 1)] - cn[at(i - V)]; } }
        { double a = 0; for (int i = 0; i < NC; i++) a += nv[q][i]; wq[q] = float(NC / std::max(a, 1e-3)); }
      }
      double e = 0;
      for (int j = 0; j < n; j++) for (int d = 0; d < ND; d++) { const int i = dat[l_][rs[j]][d]; cf a = 0; float w = 0; for (int q = 0; q < nq; q++) { const cf h_ = Hp[pt[j]][q][i] * ph[size_t(q * n + j)]; a += std::conj(h_) * Z(q, j)[i] / nv[q][i]; w += std::norm(h_) / nv[q][i]; }
        // 2e-4: see equalise(). 4: one dead carrier must not decide.
        w = std::max(w, 1e-6f); const cf v = a / w * scr[l_][rs[j]][d]; const float o = std::max(1 / w, 2e-4f); sy[size_t(j) * ND + d] = v; sn[size_t(j) * ND + d] = o; e += std::min(o, 4.f);
        if (it < 2) { cf x; float p; soft<M>(v, o, x, p); dr[size_t(j) * NC + i] = x * scr[l_][rs[j]][d]; dp[size_t(j) * NC + i] = p; } }
      // 2.5 dB more generous than the limits in deep(): two rounds are still to come [G].
      ev = float(e / (double(n) * ND)); if (it == 0 && 10 * std::log10(std::max(ev, 1e-9f)) > (M == 6 ? -5.5f : M == 4 ? -1.7f : 2.5f)) return; // hopeless by the pilots alone
      if (it == 0 && !swapped) { // which modulation? The fourth power tells QPSK (1) from 16QAM (1.32), the noise allowed for
        double a = 0, b4 = 0, w1 = 0, wq = 0; for (size_t i = 0; i < sy.size(); i++) { const double o = sn[i]; if (o > .5) continue; const double q = std::norm(sy[i]); a += q; b4 += q * q; w1 += 1 + o; wq += 4 * o + 2 * o * o; cntk++; }
        // 4000 points, .35 and .16 [G]. 1.32: 16QAM's kurtosis.
        if (cntk > 4000 && a > 0 || ev > .35f) { const double g2 = (w1 / a) * (w1 / a), k = b4 * g2, kq = cntk + wq, k16 = 1.32 * cntk + wq; const bool qpsk = ev > .16f ? ev > .35f || M == 2 : k < (kq + k16) / 2; /* much noise hides the shape: then as before, and with very much only QPSK can be read at all */ if (qpsk != (M == 2)) { swapped = qpsk ? 2 : 4; ev = 1; return; } }
      }
      // Limits [G]: well inside what the code repairs.
      if (it == 1 && 10 * std::log10(std::max(ev, 1e-9f)) < (M == 6 ? -14.f : M == 4 ? -8.5f : -3.5f)) break; // good enough: no third round
    }
    for (int j = 0; j < n; j++) { int row = (rs[j] - 2) % 12; std::copy(&sy[size_t(j) * ND], &sy[size_t(j) * ND] + ND, s); std::copy(&sn[size_t(j) * ND], &sn[size_t(j) * ND] + ND, nl); if (l_) { const int k = (rs[j] - 2) / 2, port = K[pos[l_][rs[j]][of[j]]] & 1, a = k % 3 == 1 ? 1 : -1; if (rs[j] & 1) { const float o = float(port ? -a : a); for (int d = 0; d < ND; d++) s[d] = std::conj(s[d]) * o; } row = (2 * k + (((5 >> (k % 3)) & 1) ^ port)) % 12; } if (sink) std::copy(s, s + ND, sink + size_t(row) * ND); demap<M>(&llr[size_t(row) * ND * M]); }
  }
  // Max-log Gray demap, I then Q, MSB first; positive = bit 0; the first bit's sense is opposite to the rest on air.
  template <int M> __attribute__((always_inline)) void demap(float *o) {
    constexpr int H = M / 2, Q = 1 << H; constexpr float A = M == 6 ? 6.4807407f : M == 4 ? 3.1622777f : 1.4142136f;
    for (int d = 0; d < ND; d++) for (int q = 0; q < 2; q++) {
      const float v = q ? s[d].imag() : s[d].real(); float m0[H], m1[H]; for (int b = 0; b < H; b++) m0[b] = m1[b] = 1e9f;
      for (int l = 0; l < Q; l++) { const float e = v - (2 * l - (Q - 1)) / A, e2 = e * e; const int gr = l ^ (l >> 1); for (int b = 0; b < H; b++) { float &t = (gr >> (H - 1 - b)) & 1 ? m1[b] : m0[b]; t = std::min(t, e2); } }
      for (int b = 0; b < H; b++) o[d * M + q * H + b] = (m1[b] - m0[b]) / nl[d] * ((q == 0 && b == 0) ? 1.f : -1.f);
    }
  }
  // One factor for all. [M] .87 is right, .80 lost blocks of which only 8 symbols were there.
  // Layered normalised min-sum on 8-bit values, 16 codewords at a time.
  std::vector<b16> tot = std::vector<b16>(2304), msg;
  __attribute__((noinline)) void ldpc(BlockResult &B) {
    msg.resize(T.edge.size()); B.words = 0; const b16 zero = v_set(0), cap = v_set(MCAP); bool ok[48];
    // Makes the mean size of all soft bits QMEAN, whatever the signal; 60 keeps a few very sure ones from deciding it [G].
    float m = 0; int cnt = 0; for (float v : llr) if (v != 0) { m += std::min(std::abs(v), 60.f); cnt++; } const float sc = cnt ? QMEAN * cnt / m : 0;
    // A bit that is known a little must not become 0, which means "not received".
    std::vector<int8_t> q(llr.size()); for (size_t i = 0; i < llr.size(); i++) { const float v = std::clamp(llr[i] * sc, -float(QCAP), float(QCAP)); q[i] = int8_t(v < 0 ? v - .5f : v + .5f); if (!q[i] && llr[i] != 0) q[i] = llr[i] < 0 ? -1 : 1; }
    const std::vector<int> &ga = B.bits == 6 ? T.gather : gat[B.bits / 2 - 1]; for (int g = 0; g < 8 * B.bits; g += VW) {
      alignas(16) int8_t t16[16];
      for (int i = 0; i < 2304; i++) { for (int w = 0; w < VW; w++) t16[w] = q[ga[size_t(g + w) * 2304 + i]]; tot[i] = v_load(t16); }
      std::fill(msg.begin(), msg.end(), zero); b16 bad = zero;
      for (int it = 0;; it++) {
        bad = zero;
        // An exact 0 counts as wrong: nothing was decided there. Looking every 32 checks: most rounds fail early.
        for (int c = 0; c < mt; c++) { b16 p = T.target[c] ? v_set(-1) : zero, z = zero; for (int e = T.start[c]; e < T.start[c + 1]; e++) { const b16 t = tot[T.edge[e]]; p = v_xor(p, t); z = v_or(z, v_eq(t, zero)); } bad = v_or(bad, v_or(v_signs(p), z)); if ((c & 31) == 31 && v_all(bad)) break; }
        if (!v_any(bad) || it == ITER) break;
        for (int c = 0; c < mt; c++) {
          const int a = T.start[c], n = T.start[c + 1] - a; b16 t[EMAX], ab[EMAX], m1 = v_set(127), m2 = m1, sg_ = T.target[c] ? v_set(-1) : zero;
          for (int e = 0; e < n; e++) { t[e] = v_sub(tot[T.edge[a + e]], msg[a + e]); ab[e] = v_abs(t[e]); sg_ = v_xor(sg_, t[e]); m2 = v_min(m2, v_max(ab[e], m1)); m1 = v_min(m1, ab[e]); }
          // 7/8: the .87 above, made of shifts because there is no 8 bit multiply that rounds this way.
          m1 = v_min(m1, cap); m2 = v_min(m2, cap); const b16 r1 = v_78(m1), r2 = v_78(m2);
          for (int e = 0; e < n; e++) { const b16 nm = v_neg_if(v_xor(sg_, t[e]), v_sel(v_eq(v_min(ab[e], cap), m1), r2, r1)); msg[a + e] = nm; tot[T.edge[a + e]] = v_add(t[e], nm); }
        }
      }
      alignas(16) int8_t bd[16]; v_store(bd, bad); for (int w = 0; w < VW; w++) { ok[g + w] = !bd[w]; B.words += !bd[w]; }
      if (v_any(bad)) break; // a block needs all its codewords
      for (int i = 0; i < 1152; i++) { v_store(t16, tot[i]); for (int w = 0; w < VW; w++) if (ok[g + w]) bits[g + w][i] = t16[w] < 0; }
    }
  }
  void record(BlockResult &B) {
    // Turn 28: the codewords of a 64QAM block begin with number 28 [M]; the other modulations begin with 0 [M].
    const int nw = 8 * B.bits, nr = nw / 2, turn = B.bits == 6 ? 28 : 0; std::vector<uint8_t> o(size_t(nr) * 288, 0);
    for (int w = 0; w < nw; w++) for (int b = 0; b < 1152; b++) {
      // "+ 1": the encoder starts each square one bit later than the standard's drawing [M]. 5097: start of the scrambler [M].
      const size_t k = size_t(w) * 1152 + b; const int v = bits[(w + turn) % nw][b / 96 * 96 + (b % 96 + 1) % 96] ^ T.seq[(5097 + k) % 32767];
      o[k >> 3] |= uint8_t(v << (7 - (k & 7)));
    }
    // The header is repeated in each row, so it can be checked against itself; 5a ends it. There is no checksum we know of.
    for (int r = 1; r < nr; r++) if (std::memcmp(&o[0], &o[size_t(r) * 288], 8)) return;
    if (o[7] != 0x5a) return;
    // The offset of the video is given in units of 1/32 byte [M]; why is not known.
    const int len = o[1] << 8 | o[2]; const size_t off = ((uint32_t(o[3]) << 24 | o[4] << 16 | o[5] << 8 | o[6]) / 32);
    std::vector<uint8_t> d; d.reserve(6720); for (int r = 0; r < nr; r++) d.insert(d.end(), &o[size_t(r) * 288 + 8], &o[size_t(r) * 288] + 288);
    if (off + len > d.size()) return;
    // The rest of the block must be zero: another check for free.
    for (size_t i = off + len; i < d.size(); i++) if (d[i]) return;
    B.rec.seq = o[0]; B.rec.len = len; B.rec.data.assign(d.begin() + off, d.begin() + off + len); B.rec.user.assign(d.begin(), d.begin() + off); B.ok = true;
  }
};
} // namespace avrx
