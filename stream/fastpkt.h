// One Avatar burst (115200 samples at 22.4 MS/s) -> one VHT80 MCS3 frame of 64980 bytes that looks like it on the air. Matrices from tables/mktab.py.
// Labels: [M] measured, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX). WiFi numbers without a label: IEEE 802.11ac (VHT, 80 MHz).
// Why MCS3 with the short guard interval: 16 points are enough to come near the waveform, and 4 ms hold start signal, header and three blocks [M: with
// the
// real goggles]. 65440 bytes made the sender hang [M], 64980 did not.
#pragma once
#include <immintrin.h>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
struct FastPkt {
  // 234 data carriers, 72 = one symbol at 20 MS/s (3.6 us), 936 = coded bits in a symbol.
  using cf = std::complex<float>; static constexpr int C = 234, S20 = 72, NCB = 936; int NS, NB, R, NSEL, Lb, La, ND, NPIL, w0, w1, g0; double O; float sgn = 1;
  std::vector<int> rows, sel; std::vector<uint8_t> hd, scr; std::vector<cf> pre; std::vector<float> pilr, pili, Qr, Qi; int QL, QS; std::vector<uint64_t> TM, TS; std::vector<uint8_t> isfar; std::vector<float> taps; static constexpr int NT = 48;
  // Pilots of the 80 MHz format.
  static int car(int k) { static int t[C]; static bool ok = [] { int n = 0; for (int c = -122; c <= 122; c++) { if (std::abs(c) <= 1) continue; bool p = false; for (int q : {-103, -75, -39, -11, 11, 39, 75, 103}) p |= c == q; if (!p) t[n++] = c; } return true; }(); (void)ok; return t[k]; }
  // window: symbols w0..w1-1 of the 14 (own symbol = Lb), feedback: from symbol g0 of the 5 past ones
  // [M] 4 7 4: error in the band -4.6 dB; the slow way with everything (tables/mkfull.py) gives -4.4.
  FastPkt(const std::string &fn, int W0 = 4, int W1 = 7, int G0 = 4) : w0(W0), w1(W1), g0(G0) {
    FILE *f = std::fopen(fn.c_str(), "rb"); if (!f) { std::perror(fn.c_str()); std::exit(1); } int h[8]; auto rd = [&](void *p, size_t n) { if (std::fread(p, 1, n, f) != n) { std::fprintf(stderr, "short table\n"); std::exit(1); } };
    rd(h, sizeof h); NS = h[0]; NB = h[1]; R = h[2]; NSEL = h[3]; Lb = h[4]; La = h[5]; ND = h[6]; NPIL = h[7]; rd(&O, 8); rows.resize(R); sel.resize(NSEL); rd(rows.data(), 4 * R); rd(sel.data(), 4 * NSEL);
    const int WT = (Lb + La) * S20, WG = Lb * C; std::vector<cf> P(size_t(R) * WT), G(size_t(R) * WG), pil(NPIL); rd(P.data(), P.size() * 8); rd(G.data(), G.size() * 8); rd(pil.data(), pil.size() * 8);
    std::vector<uint8_t> M(size_t(NCB) * (ND + 6)), S(size_t(ND) * NSEL); rd(M.data(), M.size()); rd(S.data(), S.size()); pre.resize(4096); rd(pre.data(), 4096 * 8); hd.resize(24); rd(hd.data(), 24); scr.resize(size_t(NS) * ND); rd(scr.data(), scr.size()); std::fclose(f);
    for (auto c : pil) pilr.push_back(c.real()), pili.push_back(c.imag());
    const int a = (w1 - w0) * S20, b = (Lb - g0) * C; QL = a + b; QS = (QL + 7) & ~7; Qr.assign(size_t(R) * QS, 0); Qi = Qr; for (int r = 0; r < R; r++) { for (int i = 0; i < a; i++) { cf v = P[size_t(r) * WT + w0 * S20 + i]; Qr[size_t(r) * QS + i] = v.real(); Qi[size_t(r) * QS + i] = v.imag(); } for (int i = 0; i < b; i++) { cf v = -G[size_t(r) * WG + g0 * C + i]; Qr[size_t(r) * QS + a + i] = v.real(); Qi[size_t(r) * QS + a + i] = v.imag(); } }
    auto tab = [](std::vector<uint64_t> &T, int in, int out, int W, auto bit) { const int nt = (in + 7) / 8; T.assign(size_t(nt) * 256 * W, 0); for (int t = 0; t < nt; t++) for (int v = 1; v < 256; v++) { uint64_t *d = &T[(size_t(t) * 256 + v) * W]; const int lo = __builtin_ctz(v); if (v & (v - 1)) { const uint64_t *x = &T[(size_t(t) * 256 + (v & (v - 1))) * W], *y = &T[(size_t(t) * 256 + (1 << lo)) * W]; for (int i = 0; i < W; i++) d[i] = x[i] ^ y[i]; } else if (t * 8 + lo < in) for (int o = 0; o < out; o++) if (bit(o, t * 8 + lo)) d[o >> 6] |= 1ull << (o & 63); } };
    tab(TM, ND + 6, NCB, 16, [&](int o, int i) { return M[size_t(o) * (ND + 6) + i]; }); tab(TS, NSEL, ND, 8, [&](int o, int i) { return S[size_t(o) * NSEL + i]; });
    // 11.5 MHz: carriers farther from the video than that do not disturb it (it reaches to 9.45); there only the sign is wished for, which leaves more
    // freedom.
    for (int r : rows) isfar.push_back(std::abs(car(r) * .3125 - O) >= 11.5);
    // 25 / 28 resampler: 48 taps, Kaiser window with 7 [G].
    taps.resize(25 * NT); for (int p = 0; p < 25; p++) { double s = 0; for (int i = 0; i < NT; i++) { const double x = i - NT / 2 + 1 - p / 25., fc = 20 / 22.4, u = x / (NT / 2.); const double w = std::abs(u) < 1 ? std::cyl_bessel_i(0., 7 * std::sqrt(1 - u * u)) : 0, v = w * (x == 0 ? 1 : std::sin(M_PI * fc * x) / (M_PI * fc * x)); taps[p * NT + i] = float(v); s += v; } for (int i = 0; i < NT; i++) taps[p * NT + i] /= float(s); }
  }
  // Start of a well known random number generator (xorshift). The bits it fills in are those nobody sees.
  struct Work { std::vector<cf> x; std::vector<float> tr, ti, hr, hi, vr, vi; std::vector<uint8_t> bits; uint64_t rng = 88172645463325252ull; };
  static void vxor(uint64_t *d, const uint64_t *T, const uint64_t *in, int nin, int W) { for (int i = 0; i < W; i++) d[i] = 0; const uint8_t *b = reinterpret_cast<const uint8_t *>(in); const int nt = (nin + 7) / 8; if (W == 16) { __m256i a0{}, a1{}, a2{}, a3{}; for (int t = 0; t < nt; t++) { const __m256i *p = reinterpret_cast<const __m256i *>(T + (size_t(t) * 256 + b[t]) * 16); a0 = _mm256_xor_si256(a0, _mm256_loadu_si256(p)); a1 = _mm256_xor_si256(a1, _mm256_loadu_si256(p + 1)); a2 = _mm256_xor_si256(a2, _mm256_loadu_si256(p + 2)); a3 = _mm256_xor_si256(a3, _mm256_loadu_si256(p + 3)); } __m256i *q = reinterpret_cast<__m256i *>(d); _mm256_storeu_si256(q, a0); _mm256_storeu_si256(q + 1, a1); _mm256_storeu_si256(q + 2, a2); _mm256_storeu_si256(q + 3, a3); }
    else { __m256i a0{}, a1{}; for (int t = 0; t < nt; t++) { const __m256i *p = reinterpret_cast<const __m256i *>(T + (size_t(t) * 256 + b[t]) * 8); a0 = _mm256_xor_si256(a0, _mm256_loadu_si256(p)); a1 = _mm256_xor_si256(a1, _mm256_loadu_si256(p + 1)); } __m256i *q = reinterpret_cast<__m256i *>(d); _mm256_storeu_si256(q, a0); _mm256_storeu_si256(q + 1, a1); } }
  static float hsum(__m256 v) { __m128 a = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1)); a = _mm_add_ps(a, _mm_movehl_ps(a, a)); return _mm_cvtss_f32(_mm_add_ss(a, _mm_shuffle_ps(a, a, 1))); }
  // what goes on the air: start signal (a 1024-point symbol four times, level sb) and the burst 21.875 kHz lower -> 119296 samples at 22.4 MS/s
  void air(const cf *burst, float sb, cf *x) const {
    // 21875 Hz = two carriers: the burst lies that much lower than the start signal [M on recordings: the copies of the header agree only so].
    for (int i = 0; i < 4096; i++) x[i] = pre[i] * sb; cf ph(1), st = std::polar(1.f, float(-2 * M_PI * 21875 / 22.4e6)); for (int i = 0; i < 115200; i++) { if (!(i & 1023)) ph = cf(std::polar(1., -2 * M_PI * 21875 / 22.4e6 * i)); x[4096 + i] = burst[i] * ph; ph *= st; }
  }
  // burst: 115200 samples; out: NB bytes
  void make(const cf *burst, uint8_t *out, Work &w) const {
    const int NX = 4096 + 115200; double e = 0; for (int i = 0; i < 115200; i++) e += std::norm(burst[i]); const float sb = float(std::sqrt(e / 115200)); w.x.assign(NX + 2 * NT + 16, cf(0)); cf *x = w.x.data() + NT;
    air(burst, sb, x);
    // 60 / 256: mean power of a packet's carriers when only those under the video are filled. + 12: filler samples, see tables/mkfull.py.
    const float g = std::sqrt(60.f / 256) / (sb * std::sqrt(float(NX) / (NX + 12))); const int TL = (Lb + NS + La) * S20; w.tr.assign(TL + 8, 0); w.ti = w.tr;
    // 460 = 5 symbols of lead and 5 us (100 samples) in which the packet has begun and the burst has not.
    { const std::complex<double> s = std::polar(1., 2 * M_PI * O / 20); std::complex<double> p; for (int m = 0; m < TL; m++) { const int k = m - 460; if (!(m & 255)) p = std::polar(1., 2 * M_PI * std::fmod(O * k / 20, 1.)); if (k >= 0) { const long a = long(k) * 28; const int i0 = int(a / 25), q = int(a % 25); if (i0 < NX) { const float *t = &taps[q * NT]; const cf *u = x + i0 - NT / 2 + 1; float re = 0, im = 0; for (int i = 0; i < NT; i++) re += t[i] * u[i].real(), im += t[i] * u[i].imag(); const cf v = cf(re * g, im * g) * cf(p); w.tr[m] = v.real(); w.ti[m] = v.imag(); } } p *= s; } for (int m = 0; m < TL && m < NPIL; m++) w.tr[m] -= pilr[m], w.ti[m] -= pili[m]; }
    w.hr.assign(size_t(Lb + NS) * C + 8, 0); w.hi = w.hr; w.vr.assign(QS, 0); w.vi = w.vr; const float SC = std::sqrt(10.f); static const float LV[4] = {-3, 3, -1, 1};
    const int BW = NS * ND; w.bits.assign(BW, 0); auto put = [&](int k, const uint64_t *co) { float *hr = &w.hr[size_t(k + Lb) * C], *hi = &w.hi[size_t(k + Lb) * C]; for (int c = 0; c < C; c++) { const int q = int(co[c >> 4] >> ((c & 15) * 4)) & 15; hr[c] = LV[q & 3] / SC; hi[c] = LV[q >> 2] / SC; } };
    // The free bits are random: with zeros the unused half of the band would show single strong lines.
    auto rnd = [&] { w.rng ^= w.rng << 13; w.rng ^= w.rng >> 7; w.rng ^= w.rng << 17; return w.rng; };
    // The first symbol holds the frame's own header, so it cannot be shaped; the start signal begins later. 48 bits: service field and frame length.
    uint64_t z[8], co[16], past = 0; { for (int i = 0; i < ND; i++) w.bits[i] = (i < 48 ? 0 : i < 48 + 192 ? hd[(i - 48) / 8] >> ((i - 48) & 7) & 1 : rnd() >> 40 & 1) ^ scr[i]; std::memset(z, 0, sizeof z); for (int i = 0; i < ND; i++) z[(i + 6) >> 6] |= uint64_t(w.bits[i]) << ((i + 6) & 63); vxor(co, TM.data(), z, ND + 6, 16); put(0, co); for (int i = 0; i < 6; i++) past |= uint64_t(w.bits[ND - 6 + i]) << i; }
    const int a = (w1 - w0) * S20, b = (Lb - g0) * C; std::vector<float> yr(R), yi(R);
    for (int k = 1; k < NS; k++) {
      std::memcpy(w.vr.data(), &w.tr[size_t(k + w0) * S20], a * 4); std::memcpy(w.vi.data(), &w.ti[size_t(k + w0) * S20], a * 4); std::memcpy(w.vr.data() + a, &w.hr[size_t(k + g0) * C], b * 4); std::memcpy(w.vi.data() + a, &w.hi[size_t(k + g0) * C], b * 4);
      const float *vr = w.vr.data(), *vi = w.vi.data(); int r = 0;
      for (; r < R; r += 3) { const int n = std::min(3, R - r); __m256 A[3]{}, B[3]{}; const float *qr = &Qr[size_t(r) * QS], *qi = &Qi[size_t(r) * QS]; if (n == 3) for (int i = 0; i < QS; i += 8) { const __m256 p = _mm256_loadu_ps(vr + i) , q = _mm256_loadu_ps(vi + i); for (int j = 0; j < 3; j++) { const __m256 c = _mm256_loadu_ps(qr + size_t(j) * QS + i), d = _mm256_loadu_ps(qi + size_t(j) * QS + i); A[j] = _mm256_fnmadd_ps(d, q, _mm256_fmadd_ps(c, p, A[j])); B[j] = _mm256_fmadd_ps(d, p, _mm256_fmadd_ps(c, q, B[j])); } } else for (int j = 0; j < n; j++) for (int i = 0; i < QS; i += 8) { const __m256 p = _mm256_loadu_ps(vr + i), q = _mm256_loadu_ps(vi + i), c = _mm256_loadu_ps(qr + size_t(j) * QS + i), d = _mm256_loadu_ps(qi + size_t(j) * QS + i); A[j] = _mm256_fnmadd_ps(d, q, _mm256_fmadd_ps(c, p, A[j])); B[j] = _mm256_fmadd_ps(d, p, _mm256_fmadd_ps(c, q, B[j])); } for (int j = 0; j < n; j++) yr[r + j] = hsum(A[j]), yi[r + j] = hsum(B[j]); }
      uint64_t want[16]{}; auto q2 = [&](float v, bool far) { v *= SC; const unsigned s = v > 0, in = far || std::abs(v) < 2; return s | in << 1; }; for (int j = 0; j < R; j++) want[rows[j] >> 4] |= uint64_t(q2(yr[j], isfar[j]) | q2(yi[j], isfar[j]) << 2) << ((rows[j] & 15) * 4);
      for (int i = 0; i < 8; i++) z[i] = rnd(); z[0] = (z[0] & ~63ull) | past; z[7] &= (1ull << (ND + 6 - 448)) - 1; vxor(co, TM.data(), z, ND + 6, 16);
      // How far the wanted bits are off, and which input bits put them right: the matrix S is made so that this one step is exact.
      uint64_t er[8]{}, fx[8]; for (int i = 0; i < 16; i++) want[i] ^= co[i]; for (int i = 0; i < NSEL; i++) er[i >> 6] |= (want[sel[i] >> 6] >> (sel[i] & 63) & 1) << (i & 63); vxor(fx, TS.data(), er, NSEL, 8);
      for (int i = 7; i > 0; i--) z[i] ^= fx[i] << 6 | fx[i - 1] >> 58; z[0] ^= fx[0] << 6; vxor(co, TM.data(), z, ND + 6, 16); put(k, co); uint8_t *o = &w.bits[size_t(k) * ND]; for (int i = 0; i < ND; i++) o[i] = z[(i + 6) >> 6] >> ((i + 6) & 63) & 1; past = 0; for (int i = 0; i < 6; i++) past |= uint64_t(o[ND - 6 + i]) << i;
    }
    std::memcpy(out, hd.data(), 24); for (int i = 24; i < NB; i++) { unsigned v = 0; const uint8_t *u = &w.bits[48 + size_t(i) * 8], *s = &scr[48 + size_t(i) * 8]; for (int j = 0; j < 8; j++) v |= unsigned(u[j] ^ s[j]) << j; out[i] = uint8_t(v); }
  }
};
