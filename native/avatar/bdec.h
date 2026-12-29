// The beacon's layout (9 symbols, 432 carriers 10.9375 kHz apart, 512 points at 5.6 MS/s, prefix 64, rate-1/2 WiMAX code) is taken from recordings of
// real
// goggles [M]. [M] those recordings rebuilt as signals: 308 of 309 read, also at 0 dB signal to noise; 290 of 309 at -3 dB.
// Labels: [M] measured, [C] read from firmware code, [G] a guess. The numbers of loops, widths and factors below are all [G] unless they say otherwise.
// Reads the goggles' beacon out of one 819 us capture (20 MS/s). The beacon is longer (937 us), so only its symbols 1..8 are needed: 1, 2 known, 3..8 data.
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>
#include "beacongen_tables.h"
#include "norm_map.h"
struct BeaconDec {
  // 63: samples before symbol 0 [M]. 25 / 7 = 20 / 5.6.
  using C = std::complex<float>; using D = std::complex<double>; static constexpr int kSym = 576, kLead = 63, kT = 24; static constexpr double kR = 25. / 7;   // input samples per beacon sample
  struct Got { bool found = false, ok = false, second = false; int fixed = 0; double at = 0; double cfo = 0; float score = 0; int wrong = 0; uint8_t m[36]{}; };   // at: sample (20 MS/s) where the beacon begins, may be negative
  std::vector<float> h; D tw[512]; std::vector<C> ref; double cfo = 0; bool have = false;                  // cfo: kept from the last good one
  BeaconDec() { for (int k = 0; k < 512; k++) tw[k] = std::polar(1., -2 * M_PI * k / 512); h.resize(25 * (2 * kT * 4 + 1)); 
    using namespace avrx; ref.resize(2 * kSym); for (int k = 0; k < kSym; k++) ref[k] = {float(gen::kHead[2 * (kLead + kSym + k)]), float(gen::kHead[2 * (kLead + kSym + k) + 1])};
    // 296 and 215: carriers sit at -216 .. -1 and 1 .. 216, the one in the middle is empty.
    D x[512]{}; for (int k = 0; k < 432; k++) x[bin(k)] = (gen::kSym2[k / 8] >> (k % 8) & 1) ? -1. : 1.; for (int n = 0; n < 512; n++) { D s = 0; for (int k = 0; k < 512; k++) s += x[k] * std::conj(tw[k * n % 512]); s /= std::sqrt(432.); ref[kSym + 64 + n] = C(s); if (n >= 448) ref[kSym + n - 448] = C(s); } }
  static int bin(int k) { return k < 216 ? k + 296 : k - 215; }
  // beacon samples at 5.6 MS/s: position p (input samples) and following
  // W 36, .8, 64 steps: a windowed sinc, cut a little inside the narrower band; linear between the table's steps.
  static void take(const std::vector<C> &x, double p, int n, double f, C *o) {                             // f: cycles per input sample
    constexpr int W = 36; const double fc = .8 / kR; static std::vector<float> tab; static bool init = [] { tab.resize(2 * W * 64 + 65); const double fc = .8 / kR; for (int i = 0; i < int(tab.size()); i++) { const double t = i / 64. - W; const double w = .5 + .5 * std::cos(M_PI * std::clamp(t / W, -1., 1.)); tab[i] = float((std::abs(t) < 1e-9 ? fc : std::sin(M_PI * fc * t) / (M_PI * t)) * w); } return true; }(); (void)init; (void)fc;
    for (int i = 0; i < n; i++) { const double at = p + i * kR; const int c = int(std::floor(at)); const float fr = float(at - c); C s = 0; for (int k = -W + 1; k < W; k++) { const int j = c + k; if (j < 0 || j >= int(x.size())) continue; const float u = (k - fr + W) * 64; const int a = int(u); const float g = tab[a] + (tab[a + 1] - tab[a]) * (u - a); s += x[j] * g; } o[i] = s * C(std::polar(1., -2 * M_PI * f * at)); } }
  void fft(const C *in, D *X) const { D a[512]; for (int n = 0; n < 512; n++) { unsigned r = 0; for (int b = 0; b < 9; b++) r |= unsigned(n >> b & 1) << (8 - b); a[r] = D(in[n]); } for (int n = 2; n <= 512; n *= 2) for (int s = 0; s < 512; s += n) for (int k = 0; k < n / 2; k++) { const D u = a[s + k], v = a[s + k + n / 2] * tw[k * (512 / n)]; a[s + k] = u + v; a[s + k + n / 2] = u - v; } std::copy(a, a + 512, X); }
  // min-sum over the 288 checks; L: positive = 0. Returns the checks still wrong, c the bits
  // .75: a usual factor for a min-sum decoder.
  static int correct(const double *L, bool *c, int *fixed = nullptr) { const int E = kChkStart[288]; std::vector<float> m(E, 0.f), q(E); double T[576]; int u = 288; for (int it = 0; it < 50; it++) { std::copy(L, L + 576, T); for (int e = 0; e < E; e++) T[kChkBit[e]] += m[e]; u = 0; for (int r = 0; r < 288; r++) { int x = 0; for (int e = kChkStart[r]; e < kChkStart[r + 1]; e++) x ^= T[kChkBit[e]] < 0; u += x; } if (!u) break;
      for (int r = 0; r < 288; r++) { float a = 1e30f, b = 1e30f; int at = -1, sg = 0; for (int e = kChkStart[r]; e < kChkStart[r + 1]; e++) { q[e] = float(T[kChkBit[e]]) - m[e]; const float v = std::abs(q[e]); sg ^= q[e] < 0; if (v < a) b = a, a = v, at = e; else if (v < b) b = v; } for (int e = kChkStart[r]; e < kChkStart[r + 1]; e++) m[e] = .75f * (e == at ? b : a) * ((sg ^ (q[e] < 0)) ? -1 : 1); } }
    int n = 0; for (int k = 0; k < 576; k++) { c[k] = T[k] < 0; n += c[k] != (L[k] < 0); } if (fixed) *fixed = n; return u; }
  // Two different checks on purpose: this one works on the encoder's own table, so a mistake in one of the two would be seen.
  static int check(const double *L) { bool c[576]; int w = 0; for (int k = 0; k < 576; k++) c[k] = L[k] < 0; uint32_t iw[12]{}; for (int k = 0; k < 288; k++) iw[k / 24] |= uint32_t(c[k]) << (k % 24); for (int i = 0; i < 12; i++) for (int q = 0; q < 24; q++) { uint32_t s = 0; for (int j = 0; j < 12; j++) { const uint32_t v = avrx::gen::kParity[12 * i + j]; s ^= iw[j] & ((v << q | v >> (24 - q)) & 0xffffff); } w += (std::popcount(s) & 1) != c[288 + 24 * i + q]; } return w; }
  // x: samples; centre: the beacon's nominal centre in x, Hz
  Got read(const std::vector<C> &in, double centre, const std::vector<C> *in2 = nullptr) {
    // 2400 zeros = 120 us in front: the beacon may have begun before the capture did.
    Got g; constexpr int kPad = 2400; std::vector<C> x(in.size() + kPad); { D w = 1; const D st = std::polar(1., -2 * M_PI * centre / 20e6); for (size_t i = 0; i < in.size(); i++) { x[i + kPad] = in[i] * C(w); w *= st; if (i % 512 == 511) w /= std::abs(w); } }
    const int N = int(x.size() / kR); std::vector<C> y(N); take(x, 0, N, 0, y.data()); std::vector<double> e(N + 1); for (int i = 0; i < N; i++) e[i + 1] = e[i] + std::norm(y[i]);
    // Pieces because a carrier error turns the phase: over 13 us and 30 kHz by 140 degrees, still something left of the sum; over both symbols nothing
    // would be.
    // place: the two known symbols in pieces of 72 samples (13 us), phase steps between the pieces ignored: any carrier error up to 30 kHz
    constexpr int P = 72, Q = 2 * kSym / P; int bi = -1; float bs = 0; std::vector<C> r(ref); if (have) for (int i = 0; i < 2 * kSym; i++) r[i] *= C(std::polar(1., 2 * M_PI * cfo * i / 5.6e6));
    if (N < 2 * kSym) return g; double er = 0; for (auto v : ref) er += std::norm(v);
    for (int i = 0; i + 2 * kSym <= N; i++) { float s = 0; for (int p = 0; p < Q; p += (i % 2 ? 2 : 1) * 0 + 1) { C c = 0; const C *a = &y[i + p * P], *b = &r[p * P]; float re = 0, im = 0; for (int k = 0; k < P; k++) { re += a[k].real() * b[k].real() + a[k].imag() * b[k].imag(); im += a[k].imag() * b[k].real() - a[k].real() * b[k].imag(); } c = {re, im}; s += std::abs(c); } s /= float(std::sqrt((e[i + 2 * kSym] - e[i]) * er) + 1e-9); if (s > bs) bs = s, bi = i; }
    // .4: the score of noise alone stays well below.
    g.score = bs; if (bs < .4f) return g; g.found = true;
    // Twice: pieces give a rough carrier error, whole symbols then a fine one.
    { D c1 = 0; D prev = 0; for (int p = 0; p < Q; p++) { D c = 0; for (int k = 0; k < P; k++) c += D(y[bi + p * P + k]) * std::conj(D(ref[p * P + k])); if (p) c1 += c * std::conj(prev); prev = c; } g.cfo = std::arg(c1) / (2 * M_PI) * 5.6e6 / P;
      for (int t = 0; t < 2; t++) { D a = 0, b = 0; for (int k = 0; k < 2 * kSym; k++) (k < kSym ? a : b) += D(y[bi + k]) * std::conj(D(ref[k])) * std::polar(1., -2 * M_PI * g.cfo * k / 5.6e6); g.cfo += std::arg(b * std::conj(a)) / (2 * M_PI) * 5.6e6 / kSym; } }
    double p0 = bi * kR; C s[512]; D X[512], H[432]; std::vector<uint8_t> k2(432); for (int k = 0; k < 432; k++) k2[k] = avrx::gen::kSym2[k / 8] >> (k % 8) & 1;
    // Timing from the slope over the carriers. Only once: the second round measures with the corrected place.
    for (int t = 0; t < 2; t++) { take(x, p0 + (kSym + 64) * kR, 512, g.cfo / 20e6, s); fft(s, X); for (int k = 0; k < 432; k++) H[k] = X[bin(k)] * (k2[k] ? -1. : 1.); D sl = 0; for (int k = 1; k < 432; k++) if (k != 216) sl += H[k] * std::conj(H[k - 1]); if (!t) p0 += -std::arg(sl) / (2 * M_PI) * 512 * kR; }
    // +-4 carriers of smoothing, never across the empty middle.
    g.at = p0 - (kLead + kSym) * kR - kPad; { D Z[432]; for (int k = 0; k < 432; k++) { D a = 0; for (int j = std::max(k / 216 * 216, k - 4); j <= std::min(k / 216 * 216 + 215, k + 4); j++) a += H[j]; Z[k] = a; } std::copy(Z, Z + 432, H); }
    if (p0 + 8 * kSym * kR > x.size() + 60 || p0 + (kSym + 40) * kR < kPad) return g;                                                    // the end is missing
    // both antennas: per carrier the weights that suppress what the known symbol does not explain (folded WiFi, noise)
    const int NA = in2 ? 2 : 1; std::vector<C> x2; if (in2) { x2.resize(in2->size() + kPad); D w = 1; const D st = std::polar(1., -2 * M_PI * centre / 20e6); for (size_t i = 0; i < in2->size(); i++) { x2[i + kPad] = (*in2)[i] * C(w); w *= st; if (i % 512 == 511) w /= std::abs(w); } }
    D HH[2][432], W[2][432], Y[2][7][432]; for (int n = 0; n < NA; n++) for (int d = 0; d < 7; d++) { take(n ? x2 : x, p0 + ((1 + d) * kSym + 64) * kR, 512, g.cfo / 20e6, s); fft(s, X); for (int k = 0; k < 432; k++) Y[n][d][k] = X[bin(k)]; }
    // Two formats: goggles that search or change over, and goggles that are linked [M]. They differ in where the bits lie.
    // [M] each symbol is turned by another quarter against the one before (tn).
    bool c[576]; for (int fm = 0; fm < 2; fm++) { const uint16_t *map = fm ? kNormMap : avrx::gen::kMap; double L[576]{}; static const D tn[4] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}}; std::vector<float> guess(7 * 432, 0); for (int k = 0; k < 432; k++) guess[k] = k2[k] ? -1 : 1;
    for (int d = 0; d < 6; d++) for (int k = 0; k < 432; k++) { const int v = map[432 * d + k]; if (v & 32768) guess[(d + 1) * 432 + k] = v & 1 ? -1 : 1; }
    D ph[7]; for (auto &v : ph) v = 1;  
    for (int it = 0; it < 4; it++) {                                                                       // channel and interference from everything known so far, then the bits again
      const int span = it ? 4 : 5; for (int n = 0; n < NA; n++) for (int k = 0; k < 432; k++) { D a = 0; double m = 1e-9; const int lo = k / 216 * 216; for (int j = std::max(lo, k - span); j <= std::min(lo + 215, k + span); j++) for (int d = 0; d < (it ? 7 : 1); d++) if (const float q = guess[d * 432 + j]; q != 0) { a += Y[n][d][j] * std::conj(ph[d] * tn[d & 3]) * double(q); m += std::abs(q); } HH[n][k] = a / m; }
      for (int k = 0; k < 432; k++) { double r0 = 1e-6, r1 = 1e-6; D r01 = 0; if (NA == 2) for (int j = std::max(0, k - 14); j <= std::min(431, k + 14); j++) for (int d = 0; d < (it ? 7 : 1); d++) if (const float q = guess[d * 432 + j]; std::abs(q) > .3f) { const double u = q > 0 ? 1 : -1; const D e0 = Y[0][d][j] - HH[0][j] * ph[d] * tn[d & 3] * u, e1 = Y[1][d][j] - HH[1][j] * ph[d] * tn[d & 3] * u; r0 += std::norm(e0); r1 += std::norm(e1); r01 += e0 * std::conj(e1); }
        // 1.03: a little extra noise, so that the matrix can always be inverted.
        if (NA == 2) { r0 *= 1.03; r1 *= 1.03; const double det = r0 * r1 - std::norm(r01); W[0][k] = (r1 * HH[0][k] - r01 * HH[1][k]) / det; W[1][k] = (r0 * HH[1][k] - std::conj(r01) * HH[0][k]) / det; } else W[0][k] = HH[0][k]; }
      std::fill(L, L + 576, 0.); double am = 0; for (int d = 1; d < 7; d++) { D c0 = 0; D Z[432]; for (int k = 0; k < 432; k++) { D z = 0; for (int n = 0; n < NA; n++) z += std::conj(W[n][k]) * Y[n][d][k]; Z[k] = z * std::conj(tn[d & 3]); c0 += Z[k] * double(it ? guess[d * 432 + k] : (map[432 * (d - 1) + k] & 32768 ? guess[d * 432 + k] : 0)); }
        ph[d] = c0 / (std::abs(c0) + 1e-12); for (int k = 0; k < 432; k++) { const int v = map[432 * (d - 1) + k]; if (!(v & 0xC000)) L[v & 1023] += (Z[k] * std::conj(ph[d])).real() * (v >> 10 & 1 ? -1 : 1); } }
      for (double v : L) am += std::abs(v); am /= 576; for (int d = 1; d < 7; d++) for (int k = 0; k < 432; k++) { const int v = map[432 * (d - 1) + k]; if (!(v & 0xC000)) guess[d * 432 + k] = float(std::tanh(1.5 * L[v & 1023] / am) * (v >> 10 & 1 ? -1 : 1)); }
      if (it < 3 && check(L) == 0) break; }
      // 60 repaired bits: with more, a code word found is more likely a wrong one. Real recorded beacons had about 20 wrong carriers of 2592 [M].
      g.wrong = correct(L, c, &g.fixed); g.second = fm == 1; if (!g.wrong && g.fixed > 60) g.wrong = 1; if (!g.wrong) break; }
   
    for (int k = 0; k < 288; k++) g.m[k / 8] |= uint8_t(c[k]) << (7 - k % 8); for (int k = 0; k < 36; k++) g.m[k] ^= avrx::gen::kWhite[k]; g.ok = g.wrong == 0; if (g.ok) { cfo = g.cfo; have = true; } return g; }
};
