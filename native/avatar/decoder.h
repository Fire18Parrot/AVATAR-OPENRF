// The Avatar link's receiver: 819 us of samples in, video blocks out. From avrx/decoder2.h, made fast enough for a phone:
// own FFT, 8-bit error correction, and no search for what is already known. Reads the two-antenna layout with a silent second port (what the VTX sends for our own beacons).
// Each row then carries one stream: pilots on every 18th carrier only, the odd row of a pair conjugated. mix20: video centre minus tuning, in MHz.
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
#include <vector>
#include "fft2048.h"
#include "simd8.h"
namespace avrx {
using cf = std::complex<float>;
constexpr int N = 2048, CP = 256, L = 2304, NC = 1728, ND = 1536, NP = 192, ROWS = 50;

inline double bessel0(double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) { t *= x * x / (4. * k * k); s += t; } return s; }   // (not in the phone's C++ library)

struct Tables {
  std::vector<int> gather, edge, start, target, P, A, seq;
  explicit Tables(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + path + " (run export_tables.py)");
    for (auto *v : {&gather, &edge, &start, &target, &P, &A, &seq}) {
      int32_t n = 0;
      if (std::fread(&n, 4, 1, f) != 1 || n <= 0 || n > 1 << 20) { std::fclose(f); throw std::runtime_error("bad tables"); }
      v->resize(n);
      if (std::fread(v->data(), 4, n, f) != size_t(n)) { std::fclose(f); throw std::runtime_error("short tables"); }
    }
    std::fclose(f);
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
      const int pr = r / 2, c = (l ? 8 + 3 * pr : 8 + 6 * r) % 9; int n = 0, d = 0;
      const int ph = (l && (r & 1) ? 1903 + (1364 * (pr - 1) + 3 * 1364) / 3 - 1364 - (pr % 3 == 1) : 1903 + 682 * r / 3) + (r >= 32 ? 231 : 0);
      for (int i = 0; i < NC; i++) {
        if (((K[i] % 9) + 9) % 9 == c) { pos[l][r][n] = i; sg[l][r][n] = T.P[(ph + n) % 2047] ? 1.f : -1.f; n++; }
        else { dat[l][r][d] = i; scr[l][r][d] = T.A[(((1758 + r % 32 - K[i]) % 2047) + 2047) % 2047] ? -1.f : 1.f; d++; }
      }
    }
    // 28/25 polyphase resampler: windowed sinc, cut at 10 MHz
    for (int p = 0; p < 28; p++) {
      double s = 0;
      for (int k = 0; k < TAPS; k++) {
        const double x = k - (TAPS / 2 - 1) - p / 28.0, w = x / (TAPS / 2.0);
        const double kb = std::abs(w) < 1 ? bessel0(6.0 * std::sqrt(1 - w * w)) / bessel0(6.0) : 0;
        h[p][k] = float((std::abs(x) < 1e-9 ? 1 : std::sin(M_PI * x) / (M_PI * x)) * kb); s += h[p][k];
      }
      for (auto &v : h[p]) v /= float(s);
    }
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
    // Bit order of the other two modulations: the same rule that gives the 64QAM table (tone s of the block sits at 5185 s mod 18432; one 768-entry order inside each codeword), taken out of that table.
    std::vector<int> ord(2304); { std::vector<int> at(110592); for (int w = 0; w < 48; w++) for (int j = 0; j < 2304; j++) at[T.gather[size_t(w) * 2304 + j]] = ((w + 20) % 48) * 2304 + j; for (int i = 0; i < 2304; i++) ord[i] = at[place(i, 6)] % 2304; }
    for (int m : {2, 4}) { auto &g = gat[m / 2 - 1]; g.resize(size_t(8 * m) * 2304); for (int w = 0; w < 8 * m; w++) for (int i = 0; i < 2304; i++) g[size_t(w) * 2304 + ord[i]] = place(w * 2304 + i, m); }
  }
  Decoder(const Decoder &) = delete;

  int bits_hint = 6;     // modulation tried first (bits per carrier); the others follow when it fails
  int need = 8;          // symbols of 12 needed to try a block
  int mix20 = 0;         // e.g. 9 when tuned to 5830 for 5839 (the capture folds, 18.9 MHz of video fits in 20)
  int layout = -1, two = 0, one = 0;  // 0 one antenna, 1 two antennas, -1 find out; shots seen in each
  int lock_shift = 999;  // known integer carrier shift (+-1 is searched); 999: search all

  ShotResult shot(const uint64_t *w, int n) {
    ShotResult R; resample(w, n, R.rms);
    const int m = int(x[0].size()), slots = (m - N - CP + 1) / L * L;
    if (slots < 3 * L) return R;
    // prefix correlation folded over the symbol
    std::vector<std::complex<double>> cs(m - N + 1); std::vector<double> es(m - N + 1);
    for (int i = 0; i < m - N; i++) {
      cf c = 0; float e = 0;
      for (int a = 0; a < 2; a++) { const cf p = x[a][i], q = x[a][i + N]; c += p * std::conj(q); e += .5f * (std::norm(p) + std::norm(q)); }
      cs[i + 1] = cs[i] + std::complex<double>(c); es[i + 1] = es[i] + e;
    }
    double best = 0; int t0 = 0; std::complex<double> bc;
    for (int i = 0; i < L; i++) {
      std::complex<double> c = 0; double e = 0;
      for (int j = i; j < slots; j += L) { c += cs[j + CP] - cs[j]; e += es[j + CP] - es[j]; }
      const double s = std::abs(c) / std::max(e, 1e-30); if (s > best) { best = s; t0 = i; bc = c; }
    }
    R.cp = float(best); if (best < .35) return R;
    const double cfo = -std::arg(bc) * FS / (2 * M_PI * N), st = -2 * M_PI * cfo / FS;
    for (auto &v : x) { std::complex<double> ph = 1, d = std::polar(1.0, st); for (int i = 0; i < m; i++) { v[i] *= cf(ph); ph *= d; if ((i & 1023) == 0) ph /= std::abs(ph); } }
    Y.clear(); std::vector<int> sym;
    for (int j = -1; j <= m / L; j++) {
      const int a = t0 + j * L, b = a + L, s = std::max(std::min(a + CP - G, m - N), 0);
      if (s < a + G || s + N > b) continue;
      sym.push_back(j); Y.emplace_back();
      for (int q = 0; q < 2; q++) {
        fft.run(&x[q][s], fo); const cf *o = fo;
        const double r = -2 * M_PI * (s - a - CP) / N; std::complex<double> ph = 1, d = std::polar(1.0, r);
        // bin f gets exp(j r f) with f = 0..N-1; r*N is a multiple of 2 pi, so signed f is the same
        for (int f = 0; f < N; f++) { Y.back()[q][f] = o[f] * cf(ph); ph *= d; }
      }
    }
    const int ns = int(sym.size()); if (ns < 4) return R;
    struct Hyp { float s, p; int b, r, l; }; std::vector<Hyp> hy; float top = 0;
    const bool quick = lock_shift != 999 && misses < 8;                        // known shift: look beside it only after misses
    // Between two steps the measured rest jumps from one side to the other. The whole step that goes with it follows from the carrier of the last good capture.
    const int at = quick && std::abs(carrier - lock_shift) < 1.5 ? int(std::lround(carrier - cfo * N / FS)) : lock_shift;
    const int b0 = lock_shift == 999 ? -18 : at - !quick, b1 = lock_shift == 999 ? 18 : at + !quick;
    std::vector<std::array<float, ROWS>> M(ns);
    for (int l = 0; l < 2; l++) for (int b = b0; b <= b1; b++) {
      if ((layout >= 0 && l != layout) || (quick && l != last_l)) continue; l_ = l;
      for (int j = 0; j < ns; j++) for (int r = 0; r < ROWS; r++) {
        float nu = 0, de = 0;
        for (int q = 0; q < 2; q++) {
          cf acc = 0; cf pv[2] = {0, 0};
          for (int k = 0; k < NP; k++) { const cf v = Y[j][q][bin(K[pos[l_][r][k]] + b)] * sg[l_][r][k]; acc += v * std::conj(pv[k & 1]); pv[k & 1] = v; de += std::norm(v); }
          nu += std::abs(acc);
        }
        M[j][r] = nu / std::max(de, 1e-30f);
      }
      float pw = 0;   // band edges only: the VTX leaks carrier at its centre
      for (int j = 0; j < ns; j++) for (int q = 0; q < 2; q++) for (int i = 0; i < NC; i = i == 39 ? NC - 40 : i + 1) pw +=   std::norm(Y[j][q][bin(K[i] + b)]);
      for (int r0 = -sym[ns - 1] + sym[0] + 3; r0 < ROWS - 3; r0++) {
        float s = 0; int cnt = 0;
        for (int j = 0; j < ns; j++) { const int r = r0 + sym[j] - sym[0]; if (r >= 0 && r < ROWS) { s += M[j][r] - .15f; cnt++; } }
        if (cnt >= 4) { hy.push_back({s, pw, b, r0, l}); top = std::max(top, s); }
      }
    }
    if (top < 1.5f) { misses++; return R; }
    const Hyp *h = nullptr; for (auto &q : hy) if (q.s > .9f * top && (!h || q.p > h->p)) h = &q;
    for (auto &q : hy) if (q.p > .98f * h->p && q.s > h->s) h = &q;    // same shift: the better layout
    l_ = h->l; (l_ ? two : one)++; R.layout = l_;
    R.sync = true; R.score = h->s / ns; R.shift = h->b; R.cfo = float(cfo + h->b * FS / N);
    R.r0 = std::max(h->r, 0); R.r1 = std::min(h->r + sym[ns - 1] - sym[0], ROWS - 1);
    R.sym0 = (t0 + double(sym[0] - h->r) * L) * 25 / 28;
    float kn = 0; int kc = 0;
    for (int g = 0; g < 4; g++) {
      int cnt = 0; for (int j = 0; j < ns; j++) { const int r = h->r + sym[j] - sym[0]; cnt += r >= 2 && r < ROWS && (r - 2) / 12 == g; }
      if (cnt < need) continue;
      BlockResult best; best.block = g; best.nsym = cnt; best.bits = bits_hint; bool any = false;
      for (int t = 0; t < 3 && !best.ok; t++) {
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
        if (!any) { kn += kb; kc += cnt; }
        B.evm = 10 * std::log10(ev / cnt); ldpc(B); if (B.words == 8 * m) record(B);
        if (!any || B.words > best.words) best = std::move(B); any = true;
      }
      if (best.ok) bits_hint = best.bits;
      BlockResult &B = best;
      R.blocks.push_back(std::move(B));
    }
    if (kc) R.kurt = kn / kc;
    bool good = false; for (auto &b : R.blocks) good |= b.ok; if (good) { misses = 0; last_l = l_; carrier = double(R.cfo) * N / FS; } else misses++;
    return R;
  }

private:
  static constexpr int TAPS = 96, G = 16, EMAX = 7, VW = 16;
public:
  cf *sink = nullptr;    // tests: 12 x 1536 equalised points of the last block
  int EQ = 2, ITER = 25; float QMEAN = 20; int QCAP = 63, MCAP = 63;   // rounds; size of the 8-bit values
private:
  static constexpr double FS = 22.4e6;
  const Tables &T; int K[NC], pos[2][ROWS][NP], dat[2][ROWS][ND]; float sg[2][ROWS][NP], scr[2][ROWS][ND]; int l_ = 0;   // l_: layout in use
  float h[28][TAPS]; int sglo[NP]; float sgc[NP][9]; int mt;
  std::vector<cf> x[2]; std::vector<std::array<std::array<cf, N>, 2>> Y;
  Fft2048 fft; cf fo[N];
  double carrier = 1e9;  // of the last good capture, in carrier steps
  int misses = 99, last_l = 1;
  int par = -1;   // active pilot comb of the row just equalised, -1 = both (one-antenna layout)
  float nl[ND]; cf s[ND]; std::vector<float> llr = std::vector<float>(12 * ND * 6); uint8_t bits[48][2304]; std::vector<int> gat[2];
  static int place(int i, int m) { const int n = int(5185L * (i / m) % 18432); return (n / 1536 * 1536 + 1535 - n % 1536) * m + m - 1 - i % m; }
  static int bin(int k) { return k & (N - 1); }

  void resample(const uint64_t *w, int n, float *rms) {
    n = n / 25 * 25; std::vector<float> re(n + TAPS * 2), im(n + TAPS * 2);
    for (int a = 0; a < 2; a++) {
      const int li = a ? 44 : 0, lq = a ? 32 : 12; double mr = 0, mi = 0;
      auto sx = [](uint64_t v) { return float(int32_t(uint32_t(v & 4095) << 20) >> 20); };
      for (int i = 0; i < n; i++) { re[TAPS + i] = sx(w[i] >> li); im[TAPS + i] = sx(w[i] >> lq); mr += re[TAPS + i]; mi += im[TAPS + i]; }
      mr /= n; mi /= n; double e = 0; cf rot[20]; for (int i = 0; i < 20; i++) rot[i] = cf(std::polar(1.0, -2 * M_PI * ((mix20 * i) % 20) / 20));
      for (int i = 0; i < n; i++) { re[TAPS + i] -= float(mr); im[TAPS + i] -= float(mi); e += re[TAPS + i] * re[TAPS + i] + im[TAPS + i] * im[TAPS + i]; if (mix20) { const cf t = cf(re[TAPS + i], im[TAPS + i]) * rot[i % 20]; re[TAPS + i] = t.real(); im[TAPS + i] = t.imag(); } }
      rms[a] = float(std::sqrt(e / n)); const float gn = float(1 / std::sqrt(std::max(e / n, 1e-12))); const int m = n / 25 * 28; x[a].resize(m);
      for (int o = 0; o < m; o++) {
        const int num = o * 25, i = num / 28; const float *c = h[num % 28], *r = &re[TAPS + i - (TAPS / 2 - 1)], *q = &im[TAPS + i - (TAPS / 2 - 1)]; float sr = 0, si = 0;
        for (int k = 0; k < TAPS; k++) { sr += c[k] * r[k]; si += c[k] * q[k]; }
        x[a][o] = cf(sr * gn, si * gn);
      }
    }
  }
template <int M> static float slice1(float v) { constexpr float A = M == 6 ? 6.4807407f : M == 4 ? 3.1622777f : 1.4142136f; constexpr int H = (1 << M / 2) - 1; const float q = std::clamp(std::round((v * A + H) * .5f), 0.f, float(H)); return (2 * q - H) / A; }

  // Moving average of num/den over 25 carriers with repeated ends.
  static void smooth(const cf *num, const float *den, cf *o) {
    constexpr int W = 12; std::complex<double> a = 0; double b = 0; auto at = [](int i) { return std::clamp(i, 0, NC - 1); };
    for (int i = -W; i <= W; i++) { a += std::complex<double>(num[at(i)]); b += den[at(i)]; }
    for (int i = 0; i < NC; i++) { o[i] = cf(a / b); a += std::complex<double>(num[at(i + W + 1)]) - std::complex<double>(num[at(i - W)]); b += den[at(i + W + 1)] - den[at(i - W)]; }
  }
  void chan(const cf *y, const cf *ref, const float *rp, cf *H) {
    cf t[NC], d[NC]; for (int i = 0; i < NC; i++) t[i] = y[i] * std::conj(ref[i]);
    smooth(t, rp, H); for (int i = 0; i < NC; i++) t[i] = (y[i] - H[i] * ref[i]) * std::conj(ref[i]);
    smooth(t, rp, d); for (int i = 0; i < NC; i++) H[i] += d[i];
  }
  // Pilot-aided start, then decision-directed channel + common inter-carrier leakage. Leaves s[]; returns the error power.
  template <int M> float equalise(int j, int r, int b, float &ku) {
    int vote[2] = {0, 0};   // neighbouring pilots: does one comb clearly dominate? (votes: the DC spike of the receiver must not decide)
    for (int k = 0; k + 1 < NP; k += 2) { double p[2] = {0, 0}; for (int q = 0; q < 2; q++) for (int h = 0; h < 2; h++) p[h] += std::norm(Y[j][q][bin(K[pos[l_][r][k + h]] + b)]);
      if (p[0] > 5 * p[1]) vote[0]++; if (p[1] > 5 * p[0]) vote[1]++; }
    par = std::max(vote[0], vote[1]) > NP / 2 * .6 ? int(vote[1] > vote[0]) : -1;
    if (!l_) par = -1;
    cf z[2][NC], H[NC]; cf num[NC]; float den[NC]; std::fill(num, num + NC, cf(0)); std::fill(den, den + NC, 0.f);
    for (int q = 0; q < 2; q++) {
      for (int i = 0; i < NC; i++) z[q][i] = Y[j][q][bin(K[i] + b)];
      cf v[NP], f[NP], acc = 0; for (int k = 0; k < NP; k++) { v[k] = z[q][pos[l_][r][k]] * sg[l_][r][k]; if (k > 1) acc += v[k] * std::conj(v[k - 2]); }
      const float sl = std::arg(acc) / 18; for (int i = 0; i < NC; i++) z[q][i] *= std::polar(1.f, -sl * K[i]);
      for (int k = 0; k < NP; k++) v[k] = z[q][pos[l_][r][k]] * sg[l_][r][k];
      float nv = 1e-9f; const int st = par < 0 ? 1 : 2, n = NP / st, o = par < 0 ? 0 : par;    // pilots o, o+st, ...
      for (int k = 0; k < n; k++) { cf t = 0; for (int c = 0; c < 9; c++) t += v[o + st * (std::min(std::max(k - 4, 0), n - 9) + c)] * sgc[k < n - 5 ? k : NP - n + k][c]; f[k] = t; nv += std::norm(v[o + st * k] - t) / n; }
      const int k0 = K[pos[l_][r][o]];
      for (int i = 0; i < NC; i++) { const float u = (K[i] - k0) / (9.f * st); const int c = std::clamp(int(std::floor(u)), 0, n - 2); const float a = std::clamp(u - c, 0.f, 1.f); H[i] = f[c] * (1 - a) + f[c + 1] * a; num[i] += std::conj(H[i]) * z[q][i] / nv; den[i] += std::norm(H[i]) / nv; }
    }
    double p2 = 0, p4 = 0;
    for (int d = 0; d < ND; d++) { const int i = dat[l_][r][d]; s[d] = num[i] / den[i] * scr[l_][r][d]; const double p = std::norm(s[d]); p2 += p; p4 += p * p; }
    ku = float(p4 / ND / (p2 / ND * p2 / ND));
    cf ref[NC], xx[NC], y[NC]; float rp[NC]; for (int k = 0; k < NP; k++) ref[pos[l_][r][k]] = par >= 0 && (k & 1) != par ? 0.f : sg[l_][r][k];
    for (int it = 0; it < EQ; it++) {
      for (int d = 0; d < ND; d++) ref[dat[l_][r][d]] = cf(slice1<M>(s[d].real()), slice1<M>(s[d].imag())) * scr[l_][r][d];
      for (int i = 0; i < NC; i++) { rp[i] = std::norm(ref[i]); num[i] = 0; den[i] = 0; }
      for (int q = 0; q < 2; q++) {
        chan(z[q], ref, rp, H); for (int i = 0; i < NC; i++) xx[i] = H[i] * ref[i];
        static const int D[4] = {-2, -1, 1, 2}; float Ar[4][5] = {}, Ai[4][5] = {}; std::complex<double> A[4][5];
        float ur[5][NC], ui[5][NC];                                            // the four neighbours of each carrier, and the error
        for (int a = 0; a < 4; a++) for (int i = 0; i < NC; i++) { const int k = i - D[a]; const cf v = xx[k < 0 ? k + NC : k >= NC ? k - NC : k]; ur[a][i] = v.real(); ui[a][i] = v.imag(); }
        for (int i = 0; i < NC; i++) { ur[4][i] = z[q][i].real() - xx[i].real(); ui[4][i] = z[q][i].imag() - xx[i].imag(); }
        for (int a = 0; a < 4; a++) for (int c = a; c < 5; c++) { float sr = 0, si = 0; for (int i = 0; i < NC; i++) { sr += ur[a][i] * ur[c][i] + ui[a][i] * ui[c][i]; si += ur[a][i] * ui[c][i] - ui[a][i] * ur[c][i]; } Ar[a][c] = sr; Ai[a][c] = si; if (c < 4) { Ar[c][a] = sr; Ai[c][a] = -si; } }
        for (int a = 0; a < 4; a++) for (int c = 0; c < 5; c++) A[a][c] = {Ar[a][c], Ai[a][c]};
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
    std::vector<float> so(er, er + ND); std::nth_element(so.begin(), so.begin() + ND / 2, so.end()); e = so[ND / 2] / .69;    // median, so a few dead carriers do not count
    constexpr int W = 12; double a = 0; for (int d = -W; d <= W; d++) a += er[std::clamp(d, 0, ND - 1)];
    for (int d = 0; d < ND; d++) { nl[d] = std::max({float(a / (2 * W + 1)), 1 / den[dat[l_][r][d]], 2e-4f}); a += er[std::min(d + W + 1, ND - 1)] - er[std::max(d - W, 0)]; }
    return float(e);
  }
  // Max-log Gray demap, I then Q, MSB first; positive = bit 0; the first bit's sense is opposite to the rest on air.
  template <int M> void demap(float *o) {
    constexpr int H = M / 2, Q = 1 << H; constexpr float A = M == 6 ? 6.4807407f : M == 4 ? 3.1622777f : 1.4142136f;
    for (int d = 0; d < ND; d++) for (int q = 0; q < 2; q++) {
      const float v = q ? s[d].imag() : s[d].real(); float m0[H], m1[H]; for (int b = 0; b < H; b++) m0[b] = m1[b] = 1e9f;
      for (int l = 0; l < Q; l++) { const float e = v - (2 * l - (Q - 1)) / A, e2 = e * e; const int gr = l ^ (l >> 1); for (int b = 0; b < H; b++) { float &t = (gr >> (H - 1 - b)) & 1 ? m1[b] : m0[b]; t = std::min(t, e2); } }
      for (int b = 0; b < H; b++) o[d * M + q * H + b] = (m1[b] - m0[b]) / nl[d] * ((q == 0 && b == 0) ? 1.f : -1.f);
    }
  }
  // Layered normalised min-sum on 8-bit values, 16 codewords at a time.
  std::vector<b16> tot = std::vector<b16>(2304), msg;
  void ldpc(BlockResult &B) {
    msg.resize(T.edge.size()); B.words = 0; const b16 zero = v_set(0), cap = v_set(MCAP); bool ok[48];
    float m = 0; int cnt = 0; for (float v : llr) if (v != 0) { m += std::min(std::abs(v), 60.f); cnt++; } const float sc = cnt ? QMEAN * cnt / m : 0;
    std::vector<int8_t> q(llr.size()); for (size_t i = 0; i < llr.size(); i++) { const float v = std::clamp(llr[i] * sc, -float(QCAP), float(QCAP)); q[i] = int8_t(v < 0 ? v - .5f : v + .5f); if (!q[i] && llr[i] != 0) q[i] = llr[i] < 0 ? -1 : 1; }
    const std::vector<int> &ga = B.bits == 6 ? T.gather : gat[B.bits / 2 - 1]; for (int g = 0; g < 8 * B.bits; g += VW) {
      alignas(16) int8_t t16[16];
      for (int i = 0; i < 2304; i++) { for (int w = 0; w < VW; w++) t16[w] = q[ga[size_t(g + w) * 2304 + i]]; tot[i] = v_load(t16); }
      std::fill(msg.begin(), msg.end(), zero); b16 bad = zero;
      for (int it = 0;; it++) {
        bad = zero;
        for (int c = 0; c < mt; c++) { b16 p = T.target[c] ? v_set(-1) : zero, z = zero; for (int e = T.start[c]; e < T.start[c + 1]; e++) { const b16 t = tot[T.edge[e]]; p = v_xor(p, t); z = v_or(z, v_eq(t, zero)); } bad = v_or(bad, v_or(v_signs(p), z)); if ((c & 31) == 31 && v_all(bad)) break; }
        if (!v_any(bad) || it == ITER) break;
        for (int c = 0; c < mt; c++) {
          const int a = T.start[c], n = T.start[c + 1] - a; b16 t[EMAX], ab[EMAX], m1 = v_set(127), m2 = m1, sg_ = T.target[c] ? v_set(-1) : zero;
          for (int e = 0; e < n; e++) { t[e] = v_sub(tot[T.edge[a + e]], msg[a + e]); ab[e] = v_abs(t[e]); sg_ = v_xor(sg_, t[e]); m2 = v_min(m2, v_max(ab[e], m1)); m1 = v_min(m1, ab[e]); }
          m1 = v_min(m1, cap); m2 = v_min(m2, cap); const b16 r1 = v_78(m1), r2 = v_78(m2);
          for (int e = 0; e < n; e++) { const b16 nm = v_neg_if(v_xor(sg_, t[e]), v_sel(v_eq(v_min(ab[e], cap), m1), r2, r1)); msg[a + e] = nm; tot[T.edge[a + e]] = v_add(t[e], nm); }
        }
      }
      alignas(16) int8_t bd[16]; v_store(bd, bad); for (int w = 0; w < VW; w++) { ok[g + w] = !bd[w]; B.words += !bd[w]; }
      for (int i = 0; i < 1152; i++) { v_store(t16, tot[i]); for (int w = 0; w < VW; w++) if (ok[g + w]) bits[g + w][i] = t16[w] < 0; }
    }
  }
  void record(BlockResult &B) {
    const int nw = 8 * B.bits, nr = nw / 2, turn = B.bits == 6 ? 28 : 0; std::vector<uint8_t> o(size_t(nr) * 288, 0);
    for (int w = 0; w < nw; w++) for (int b = 0; b < 1152; b++) {
      const size_t k = size_t(w) * 1152 + b; const int v = bits[(w + turn) % nw][b / 96 * 96 + (b % 96 + 1) % 96] ^ T.seq[(5097 + k) % 32767];
      o[k >> 3] |= uint8_t(v << (7 - (k & 7)));
    }
    for (int r = 1; r < nr; r++) if (std::memcmp(&o[0], &o[size_t(r) * 288], 8)) return;
    if (o[7] != 0x5a) return;
    const int len = o[1] << 8 | o[2]; const size_t off = ((uint32_t(o[3]) << 24 | o[4] << 16 | o[5] << 8 | o[6]) / 32);
    std::vector<uint8_t> d; d.reserve(6720); for (int r = 0; r < nr; r++) d.insert(d.end(), &o[size_t(r) * 288 + 8], &o[size_t(r) * 288] + 288);
    if (off + len > d.size()) return;
    for (size_t i = off + len; i < d.size(); i++) if (d[i]) return;
    B.rec.seq = o[0]; B.rec.len = len; B.rec.data.assign(d.begin() + off, d.begin() + off + len); B.rec.user.assign(d.begin(), d.begin() + off); B.ok = true;
  }
};
} // namespace avrx
