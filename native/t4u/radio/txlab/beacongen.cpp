#include "beacongen.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include "beacongen_tables.h"
namespace avrx {
// How it works: the beacon's waveform is cut into pieces of one Wi-Fi symbol (3.6 us). For each, find the 64QAM points of the carriers under the beacon
// whose sum comes nearest to it, then the packet bits that make the chip send those points. A symbol has 540 free bits and the points want fewer, so
// there is always a solution for the important ones.
namespace {
constexpr double kPi = 3.14159265358979323846, kFs = 40e6;
// Numbers of IEEE 802.11n, 40 MHz, MCS 7, short guard: 128 points, 16 of prefix, 108 data carriers x 6 bits x 5/6
constexpr int kN = 128, kCp = 16, kL = kN + kCp, kCoded = 648, kData = 540, kCar = 108;            // HT40, MCS7
// 2 symbols before: they hold the packet's fixed first bits. 1 after: the checksum, which the chip fills in
constexpr int kFirst = 2, kFit = 261, kSyms = kFirst + kFit + 1;                                   // WiFi symbols before, with and after the beacon
// 63 samples before the first symbol, as in the recordings of real goggles [M]. 42 and +-12 [G]
constexpr int kLead = 63, kSym = 576, kLen = kLead + 9 * kSym, kTaps = 42, kHalf = 12;             // beacon at 5.6 MS/s; reach of the resampling filter; fitted carriers +-12
// .3 and .05 [G]: level of the points (more: they hit the end of the 64QAM scale, less: rounding gets coarse) and regularisation of the least squares
// fit
constexpr double kLevel = .3, kLambda = .05;
// 71: the value the adapter's scrambler starts with in every packet, 8 of 8 [M]. Set by the adapter itself, not by us
constexpr int kSeed = 71, kTotal = 17817;                                                          // packet bytes with checksum
// Header of an ordinary Wi-Fi data frame to everybody. Content does not matter to the VTX, only the waveform; 57:42:75:05:d6:00 is a made-up sender
// address (devourer's)
constexpr uint8_t kHdr[24] = {0x40, 0, 0, 0, 255, 255, 255, 255, 255, 255, 0x57, 0x42, 0x75, 5, 0xd6, 0, 0x57, 0x42, 0x75, 5, 0xd6, 0, 0x80, 0};
static_assert(kTotal == (kSyms * kData - 22) / 8 && kBeaconBytes == kTotal - 4);

struct Cx { double r = 0, i = 0; };                                                                // plain complex: same result with and without -ffast-math
inline Cx operator*(Cx a, Cx b) { return {a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r}; }
inline Cx operator+(Cx a, Cx b) { return {a.r + b.r, a.i + b.i}; }
inline Cx operator-(Cx a, Cx b) { return {a.r - b.r, a.i - b.i}; }
inline Cx operator*(Cx a, double s) { return {a.r * s, a.i * s}; }
inline Cx conj(Cx a) { return {a.r, -a.i}; }
inline Cx turn(double t) { t -= std::floor(t); return {std::cos(2 * kPi * t), std::sin(2 * kPi * t)}; }   // t in turns

using Row = std::array<uint64_t, 9>;                                                               // 540 bits
inline void flip(Row &a, const Row &b) { for (int k = 0; k < 9; k++) a[k] ^= b[k]; }
inline int top(const Row &a) { for (int k = 8; k >= 0; k--) if (a[k]) return 64 * k + 63 - std::countl_zero(a[k]); return -1; }
inline void put(Row &a, int b) { a[b >> 6] ^= uint64_t(1) << (b & 63); }
inline bool get(const Row &a, int b) { return a[b >> 6] >> (b & 63) & 1; }

// Things that never change.
struct Fixed {
  uint8_t scr[127]; int data[kCar]; uint16_t from[kCoded];                                // scrambler, carriers, place -> coded bit
  Cx tw[256]; double h[1001];                                                                      // FFT turns, resampling filter 50/7 (scipy.signal.resample_poly)
  Fixed() {
    prbs(kSeed, scr); int n = 0;
    // all data carriers: without 0, +-1 and the pilots at +-11, 25, 53
    for (int k = -58; k <= 58; k++) { const int a = std::abs(k); if (a > 1 && a != 11 && a != 25 && a != 53) data[n++] = k; }
    // interleaver of 802.11n for 40 MHz: 18 columns, 36 rows, 3 = half the bits per point
    for (int k = 0; k < kCoded; k++) { const int i = 36 * (k % 18) + k / 18, s = 3; from[s * (i / s) + (i + kCoded - 18 * i / kCoded) % s] = uint16_t(k); }
    for (int k = 0; k < 256; k++) tw[k] = turn(k / 512.);
    // Kaiser window with 5, the default of scipy.signal.resample_poly: this port had to give the same bytes as the Python version
    auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 60; k++) { t *= x * x / (4. * k * k); s += t; } return s; };
    double sum = 0; for (int k = -500; k <= 500; k++) { const double x = .02 * kPi * k, a = k / 500.; sum += h[k + 500] = (k ? std::sin(x) / x : 1) * i0(5 * std::sqrt(std::max(0., 1 - a * a))); }
    for (double &v : h) v *= 50 / sum;
  }
  // x^7 + x^4 + 1, Wi-Fi's scrambler
  static void prbs(int seed, uint8_t *o) { int s = seed; for (int t = 0; t < 127; t++) { const int b = (s >> 6 ^ s >> 3) & 1; o[t] = uint8_t(b); s = (s << 1 | b) & 127; } }
};
Fixed &fixed_rw() { static Fixed f; return f; }
const Fixed &fixed() { return fixed_rw(); }

// Which packet bits give the wanted coded bits. The equations (and so which of them can be met) are the same for every symbol of a kind, only the
// wanted values differ. So the elimination is done once, and a symbol is then the XOR of ready columns.
struct Solver {
  struct Want { int16_t src; uint8_t past; };                                                      // src: >= 0 fitted point * 6 + bit, -1 / -2 always 0 / 1, <= -3 fixed packet bit -3-src; past: bits of the previous symbol that count
  int n = 0; std::vector<Want> want; std::vector<Row> col;
  void build(const Row &known, const std::vector<int> &in, bool act) {
    // generators 133 and 171 (octal) and the puncturing to rate 5/6: IEEE 802.11
    const Fixed &F = fixed(); static constexpr int gen[2] = {0133, 0171}, pun[6][2] = {{0, 0}, {0, 1}, {1, 0}, {2, 1}, {3, 0}, {4, 1}};
    struct Pivot { bool on = false; Row a{}, c{}; }; std::vector<Pivot> piv(kData); want.clear(); n = 0;
    auto add = [&](Row a, Want w) {
      if (n >= kData) return;
      Row c{}; put(c, n);
      for (int h; (h = top(a)) >= 0;) { if (piv[h].on) { flip(a, piv[h].a); flip(c, piv[h].c); } else { piv[h] = {true, a, c}; want.push_back(w); n++; return; } }
    };
    auto coded = [&](int carrier, int b, int src) {
      const int q = F.from[carrier * 6 + b], *p = pun[q % 6], t = q / 6 * 5 + p[0]; Row a{}; uint8_t past = 0;
      for (int d = 0; d < 7; d++) if (gen[p[1]] >> (6 - d) & 1) { if (t >= d) put(a, t - d); else past |= uint8_t(1 << (6 + t - d)); }
      add(a, {int16_t(src), past});
    };
    std::vector<uint8_t> is(kCar); for (int c : in) is[c] = 1;
    for (int t = 0; t < kData; t++) if (get(known, t)) { Row a{}; put(a, t); add(a, {int16_t(-3 - t), 0}); }
    // Order matters: the elimination drops whatever contradicts what came before. Fixed bits first, then the large bits of the wanted points, last the
    // wish for small points elsewhere
    if (act) for (int b = 0; b < 3; b++) for (size_t j = 0; j < in.size(); j++) for (int q : {b, b + 3}) coded(in[j], q, int(j) * 6 + q);   // most important bits first
    for (int g = 0; g < (act ? 1 : 2); g++) for (int c = 0; c < kCar; c++) if (is[c] == g) for (int b : {1, 2, 4, 5}) coded(c, b, b % 3 == 1 ? -2 : -1);   // elsewhere: small points
    std::vector<Row> x(kData); for (int h = 0; h < kData; h++) if (piv[h].on) { x[h] = piv[h].c; for (int l = 0; l < h; l++) if (get(piv[h].a, l)) flip(x[h], x[l]); }   // free bits stay 0
    col.assign(size_t(n), Row{}); for (int h = 0; h < kData; h++) for (int k = 0; k < n; k++) if (get(x[h], k)) put(col[size_t(k)], h);
  }
  // point: 6 bits per fitted carrier; past: last 6 bits before this symbol; base: number of its first bit in the packet
  Row solve(const uint8_t *point, uint8_t past, int base, const std::vector<uint8_t> &val) const {
    Row x{};
    for (int k = 0; k < n; k++) {
      const Want w = want[size_t(k)]; const int v = w.src >= 0 ? point[w.src / 6] >> (w.src % 6) & 1 : w.src >= -2 ? -1 - w.src : val[size_t(base - 3 - w.src)];
      const uint64_t m = -uint64_t((v ^ std::popcount(unsigned(w.past & past))) & 1); for (int q = 0; q < 9; q++) x[size_t(q)] ^= col[size_t(k)][size_t(q)] & m;
    }
    return x;
  }
};

#ifdef BEACONGEN_STATS
std::atomic<double> g_margin{1};
void margin(double v) { if (std::abs(v) > 7) return; const double u = (v - 1) / 2, d = 2 * std::abs(std::abs(u - std::floor(u)) - .5); double o = g_margin; while (d < o && !g_margin.compare_exchange_weak(o, d)) {} }
#else
inline void margin(double) {}
#endif
// Gray code of 802.11's 64QAM
uint8_t level(double v) {                                                                          // nearest of -7..7 -> its three bits, first bit lowest
  static constexpr uint8_t gray[8] = {0, 4, 6, 2, 3, 7, 5, 1}; margin(v); return gray[int(std::clamp(std::nearbyint((v - 1) / 2), -4., 3.)) + 4];
}

// Everything that depends on the beacon's place in the WiFi channel.
struct Maker {
  const Fixed &F = fixed(); std::vector<int> in; int nin = 0; std::vector<Cx> ker, phase; std::vector<uint8_t> val; Solver first, idle, act, last;
  std::vector<Cx> head; double power = 0;                                                         // the beginning, equal in every beacon

  explicit Maker(double offset) {
    const double off = offset + kBeaconFineHz; const int cen = int(std::lround(offset / (kFs / kN)));
    for (int c = 0; c < kCar; c++) if (std::abs(F.data[c] - cen) <= kHalf) in.push_back(c);
    nin = int(in.size()); const size_t n = in.size(); auto rot = [](int k) { return k > 0 ? Cx{0, 1} : Cx{1, 0}; };
    // 114: number of carriers in use. Carriers above the centre are turned by 90 degrees in 40 MHz packets (802.11n)
    auto tone = [&](int k, int t) { return turn(double(((t - kCp) * k % kN + kN) % kN) / kN) * rot(k) * (1 / std::sqrt(114.)); };
    // least squares: inv(A^H A + lambda) A^H
    std::vector<Cx> A(n * kL), M(n * n), B(n * kL); for (size_t j = 0; j < n; j++) for (int t = 0; t < kL; t++) A[j * kL + size_t(t)] = tone(F.data[in[j]], t);
    for (size_t a = 0; a < n; a++) { for (size_t b = 0; b < n; b++) { Cx s; for (size_t t = 0; t < kL; t++) s = s + conj(A[a * kL + t]) * A[b * kL + t]; if (a == b) s.r += kLambda; M[a * n + b] = s; } for (size_t t = 0; t < kL; t++) B[a * kL + t] = conj(A[a * kL + t]); }
    for (size_t c = 0; c < n; c++) {                                                               // positive definite: no pivot search needed
      const double d = M[c * n + c].r * M[c * n + c].r + M[c * n + c].i * M[c * n + c].i; const Cx q = conj(M[c * n + c]) * (1 / d);
      for (size_t k = 0; k < n; k++) M[c * n + k] = M[c * n + k] * q;
      for (size_t k = 0; k < kL; k++) B[c * kL + k] = B[c * kL + k] * q;
      for (size_t r = 0; r < n; r++) if (r != c) { const Cx f = M[r * n + c]; for (size_t k = 0; k < n; k++) M[r * n + k] = M[r * n + k] - f * M[c * n + k]; for (size_t k = 0; k < kL; k++) B[r * kL + k] = B[r * kL + k] - f * B[c * kL + k]; }
    }
    // resampling, frequency shift and least squares in one: 25 phases of the 5.6 MS/s grid against the WiFi symbol
    // 5.6 to 40 MS/s is 50 / 7; 1008 = 144 x 7 steps per Wi-Fi symbol, so only 25 different phases occur
    ker.assign(25 * n * kTaps, {}); std::vector<Cx> sh(kL); for (int t = 0; t < kL; t++) sh[size_t(t)] = turn(off * t / kFs);
    for (int r = 0; r < 25; r++) for (size_t j = 0; j < n; j++) for (int t = 0; t < kL; t++) { const Cx v = B[j * kL + size_t(t)] * sh[size_t(t)]; const int at = 2 * r + 7 * t;
      for (int m = std::max(0, (at - 1) / 50); m < kTaps; m++) { const int q = at - 50 * (m - 10); if (q > 500) continue; if (q < -500) break; Cx &k = ker[(size_t(r) * n + j) * kTaps + size_t(m)]; k = k + v * F.h[q + 500]; } }
    for (int s = 0; s < kFit; s++) phase.push_back(turn(off * (kL * double(s + kFirst)) / kFs));
    // fixed packet bits: service field and header at the start, checksum and tail at the end
    first_bits();
    Row a{}, z{}, e{}; for (int k = 0; k < 16 + 192; k++) put(a, k); for (int k = 16 + 8 * (kTotal - 4) - (kSyms - 1) * kData; k < kData; k++) put(e, k);
    first.build(a, in, false); idle.build(z, in, false); act.build(z, in, true); last.build(e, in, false);
    beginning();
  }
  void first_bits() {   // depends on the scrambler seed
    val.assign(kSyms * kData, 0); for (int k = 0; k < 24 * 8; k++) val[size_t(16 + k)] = kHdr[k / 8] >> (k % 8) & 1;
    for (size_t k = 0; k < val.size(); k++) val[k] ^= F.scr[k % 127];
    for (size_t k = 16 + 8 * kTotal; k < 22 + 8 * kTotal; k++) val[k] = 0;
  }
  void beginning() {
    head.resize(kLead + 2 * kSym); for (size_t k = 0; k < head.size(); k++) head[k] = {gen::kHead[2 * k], gen::kHead[2 * k + 1]};
    head.resize(kLead + 3 * kSym); bool neg[432]; for (int k = 0; k < 432; k++) neg[k] = gen::kSym2[k / 8] >> (k % 8) & 1; symbol(neg, 0, &head[kLead + 2 * kSym]);
    for (Cx v : head) power += v.r * v.r + v.i * v.i;
  }
  // one beacon symbol: +-1 per carrier, turned by j^q
  void symbol(const bool *neg, int q, Cx *out) const {
    static constexpr Cx turns[4] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}}; Cx x[512]; const double a = 1 / std::sqrt(432.);
    // the turn by 90 degrees from one symbol to the next, and the order of the carriers: measured on the goggles' beacon [M]
    for (int k = 0; k < 432; k++) { const int c = k < 216 ? k + 296 : k - 215; unsigned r = 0; for (int b = 0; b < 9; b++) r |= unsigned(c >> b & 1) << (8 - b); x[r] = turns[q & 3] * (neg[k] ? -a : a); }
    for (int n = 2; n <= 512; n *= 2) for (int s = 0; s < 512; s += n) for (int k = 0; k < n / 2; k++) { const Cx u = x[s + k], v = x[s + k + n / 2] * F.tw[k * (512 / n)]; x[s + k] = u + v; x[s + k + n / 2] = u - v; }
    std::copy(x + 448, x + 512, out); std::copy(x, x + 512, out + 64);
  }
  std::vector<Cx> wave(const BeaconMessage &m) const {                                             // the beacon itself, 5.6 MS/s, centre 0
    // message -> 576 coded bits -> 6 x 432 data bits
    // whitening, parity and carrier map: tables found from recordings of the goggles [M] (beacongen_tables.h)
    bool c[576], neg[432]; for (int k = 0; k < 288; k++) c[k] = (m[size_t(k / 8)] ^ gen::kWhite[k / 8]) >> (7 - k % 8) & 1;
    uint32_t iw[12]{}; for (int k = 0; k < 288; k++) iw[k / 24] |= uint32_t(c[k]) << (k % 24);
    for (int i = 0; i < 12; i++) for (int r = 0; r < 24; r++) { uint32_t s = 0; for (int j = 0; j < 12; j++) { const uint32_t g = gen::kParity[12 * i + j]; s ^= iw[j] & ((g << r | g >> (24 - r)) & 0xffffff); } c[288 + 24 * i + r] = std::popcount(s) & 1; }
    std::vector<Cx> w = head; w.resize(kLen);
    for (int k = 0; k < 6; k++) { for (int q = 0; q < 432; q++) { const int v = gen::kMap[432 * k + q]; neg[q] = v & 32768 ? v & 1 : c[v & 1023] ^ (v >> 10 & 1); } symbol(neg, k + 1, &w[size_t(kLead + (3 + k) * kSym)]); }
    return w;
  }
  std::vector<uint8_t> packet(const BeaconMessage &m) const {
    const std::vector<Cx> w = wave(m); double e = power; for (size_t k = head.size(); k < w.size(); k++) e += w[k].r * w[k].r + w[k].i * w[k].i;
    const double g = kLevel / std::sqrt(e / kLen) * std::sqrt(42.);
    std::vector<uint8_t> out(kBeaconBytes, 0); uint8_t point[kCar]{}, past = 0;
    for (int s = 0; s < kSyms; s++) {
      const int y = s - kFirst; const bool on = y >= 0 && y < kFit;
      if (on) { const int at = 1008 * y, q = at / 50 - 10, m0 = std::max(0, -q), m1 = std::min(kTaps, kLen - q); const Cx *k = &ker[size_t(at % 50 / 2 * nin) * kTaps];
        for (int j = 0; j < nin; j++, k += kTaps) { Cx a; for (int t = m0; t < m1; t++) a = a + k[t] * w[size_t(q + t)]; a = a * phase[size_t(y)] * g; point[j] = uint8_t(level(a.r) | level(a.i) << 3); } }
      const Row x = (on ? act : s == 0 ? first : s == kSyms - 1 ? last : idle).solve(point, past, s * kData, val);
      past = uint8_t(x[8] >> (kData - 6 - 512) & 63);
      for (int t = 0; t < kData; t++) { const int b = s * kData + t - 16; if (b >= 0 && b < 8 * int(kBeaconBytes)) out[size_t(b / 8)] |= uint8_t((uint8_t(get(x, t)) ^ F.scr[(b + 16) % 127]) << (b % 8)); }
    }
    return out;
  }
};

// 15.5 MHz: the beacon must stay inside the 40 MHz packet
bool offset_ok(double v) { return std::isfinite(v) && std::abs(v) <= 15.5e6; }
bool good(const BeaconPlan &p) { return offset_ok(p.beacon_off_hz) && p.channel_mhz >= 4900 && p.channel_mhz < 5924 && p.optional_channel >= 0 && p.optional_channel < 256 && p.bandwidth >= 0 && p.bandwidth < 8 && p.mcs >= 0 && p.mcs < 8; }
}  // namespace
#ifdef BEACONGEN_STATS
double beacongen_margin() { return g_margin; }
#endif

struct BeaconMaker::Tables { Maker m; explicit Tables(double off) : m(off) {} };
void BeaconMaker::reseed(int seed) { Fixed::prbs(seed, fixed_rw().scr); if (m_) const_cast<Tables &>(*m_).m.first_bits(); }
BeaconMaker::BeaconMaker(double off) noexcept { try { if (offset_ok(off)) m_ = std::make_shared<const Tables>(off); } catch (...) {} }
std::vector<uint8_t> BeaconMaker::packet(const BeaconMessage &m) const noexcept { try { return m_ && m[2] ? m_->m.packet(m) : std::vector<uint8_t>{}; } catch (...) { return {}; } }

BeaconMessage beacon_message(const BeaconPlan &p, BeaconKind kind, int i, int arg, const std::vector<uint8_t> &element) {
  // [M] read out of recorded beacons. The VTX only shows it, as far as we know [G]
  static constexpr int ramp[6] = {0x4f38, 0x56b4, 0x5998, 0x5eec, 0x6300, 0x6600};                  // measured level: rises over the first 95 connected beacons
  BeaconMessage m{}; if (p.channel_mhz < 4900 || p.channel_mhz > 5923) return m;                    // all zeros: packet() refuses it
  uint8_t e[11]{}; size_t n = std::min<size_t>(element.size(), 11); std::copy_n(element.begin(), n, e); i = std::max(i, 0); arg = std::max(arg, 0);
  const bool search = kind == BeaconKind::Search || kind == BeaconKind::SearchHeard, hand = kind == BeaconKind::Handover; int level = 0;
  // 23: element with a clock in us, 8 bytes. 100000: any start value should do [G]
  if (search) { e[0] = 0x23; const int64_t t = 100000 + int64_t(std::nearbyint(i * 7163.055)); for (int k = 0; k < 8; k++) e[1 + k] = uint8_t(t >> (8 * k)); n = 9; }
  // 04 00 and 7e34: as in the recorded handover [M]
  else if (hand) { e[0] = 4; e[1] = 0; n = 2; level = 0x7e34 >> 2; }
  // 19 beacons between two points of the ramp
  else { const double x = arg / 19.; const int k = std::min(arg / 19, 5); level = (k == 5 ? ramp[5] : int((ramp[k + 1] - ramp[k]) * (x - k) + ramp[k])) >> 2; }
  const int a = int(unsigned(p.channel_mhz) - 4900u); auto id = [&](size_t at, uint32_t v) { for (int k = 0; k < 4; k++) m[at + size_t(k)] = uint8_t(v >> (24 - 8 * k)); };
  // 22: bytes that always follow byte 2. 8 | state << 6: 48 searching, c8 connected [C]. i % 32: the counter has 5 bits [M]
  m[2] = uint8_t(22 + n); m[3] = uint8_t(8 | (search ? 1 : 3) << 6); m[4] = uint8_t(i % 32 << 3 | int(p.pair)); m[5] = uint8_t((hand ? arg & 15 : 0) << 4 | 1); m[6] = hand ? 1 : 2;
  m[7] = uint8_t(search ? 7 : hand ? 4 : p.mcs); m[8] = uint8_t(a); m[9] = uint8_t((a >> 8 & 3) | (p.optional_channel & 15) << 4); m[10] = uint8_t((p.optional_channel >> 4 & 15) | (p.bandwidth & 7) << 4);
  // 14, 15: c0 06 while searching, c0 03 otherwise, as recorded [M]; the meaning is only partly known (antenna mode [C])
  m[11] = uint8_t(level << 2); m[12] = uint8_t(level >> 6); m[14] = 0xc0; m[15] = kind == BeaconKind::Search && !p.binding && !p.pair ? 6 : 3;
  id(17, p.goggles); id(21, search && !p.search_known ? 0xffffffffu : p.vtx); std::copy_n(e, n, m.begin() + 25); return m;
}

BeaconMessage with_channel_change(BeaconMessage m, int mhz, int countdown) {
  // 0c: both flags, "video changes" and "beacon changes" [C]
  if (mhz < 4900 || mhz > 5923) return {}; const unsigned a = unsigned(mhz) - 4900u; m[7] = uint8_t((m[7] & 7) | (countdown & 31) << 3); m[8] = uint8_t(a); m[9] = uint8_t((m[9] & 0xf0) | 0x0c | (a >> 8 & 3)); return m;
}

std::vector<std::vector<uint8_t>> make_packets(const BeaconPlan &p, const std::vector<BeaconMessage> &msgs, int threads) {
  if (!good(p) || msgs.empty()) return {};
  try {
    std::map<BeaconMessage, size_t> seen; std::vector<size_t> job, same(msgs.size());               // equal messages give equal packets
    for (size_t k = 0; k < msgs.size(); k++) { const auto [it, neu] = seen.try_emplace(msgs[k], k); same[k] = it->second; if (neu) job.push_back(k); }
    std::vector<std::vector<uint8_t>> out(msgs.size()); const Maker mk(p.beacon_off_hz); std::atomic<size_t> next{0}; std::atomic<bool> bad{false};
    auto work = [&]() noexcept { try { for (size_t k; !bad && (k = next++) < job.size();) out[job[k]] = mk.packet(msgs[job[k]]); } catch (...) { bad = true; } };
    // 16 threads: more than any device here has cores for [G]
    std::vector<std::thread> pool; const size_t n = std::min(size_t(std::clamp(threads, 1, 16)), job.size());
    try { pool.reserve(n); while (pool.size() + 1 < n) pool.emplace_back(work); } catch (...) {}    // fewer threads than asked for: slower, same result
    work(); for (auto &t : pool) t.join();
    if (bad) return {};
    for (size_t k = 0; k < msgs.size(); k++) if (same[k] != k) out[k] = out[same[k]];
    return out;
  } catch (...) { return {}; }
}

std::vector<std::vector<uint8_t>> make_link_beacons(const BeaconPlan &p, int threads) {
  // 150 searching beacons = 1.07 s: longer than the VTX takes to answer; every link this project made began this way [M]. 288 - 32 = 256: from there
  // on the last 32
  // repeat
  try { std::vector<BeaconMessage> m; for (int i = 0; i < 288; i++) m.push_back(i < 150 ? beacon_message(p, BeaconKind::Search, i) : beacon_message(p, BeaconKind::Connected, i, i - 150)); return make_packets(p, m, threads); } catch (...) { return {}; }
}
std::vector<std::vector<uint8_t>> make_search_beacons(const BeaconPlan &p, int n, int threads) {
  if (n < 1 || n > 4096) return {};
  try { std::vector<BeaconMessage> m; for (int i = 0; i < n; i++) m.push_back(beacon_message(p, BeaconKind::Search, i)); return make_packets(p, m, threads); } catch (...) { return {}; }
}
std::vector<std::vector<uint8_t>> make_change_beacons(const BeaconPlan &p, int mhz, int index, int n, int threads) {
  if (n < 1 || n > 31 || index < 0 || index > 1 << 30 || mhz < 4900 || mhz >= 5924) return {};
  // 150: connected beacons start there in make_link_beacons, and the level ramp counts from there
  try { std::vector<BeaconMessage> m; for (int k = 0; k < n; k++) m.push_back(with_channel_change(beacon_message(p, BeaconKind::Connected, index + k, std::max(0, index + k - 150)), mhz, n - k)); return make_packets(p, m, threads); } catch (...) { return {}; }
}
std::vector<uint8_t> make_command_beacon(const BeaconPlan &p, int index, const std::vector<uint8_t> &element, int threads) {
  if (index < 0 || element.size() > 11) return {};
  try { auto r = make_packets(p, {beacon_message(p, BeaconKind::Connected, index, std::max(0, index - 150), element)}, threads); return r.empty() ? std::vector<uint8_t>{} : std::move(r[0]); } catch (...) { return {}; }
}
std::vector<std::complex<float>> beacon_wave(const BeaconMessage &m) {
  try { static const Maker mk(11.5e6); if (!m[2]) return {}; std::vector<std::complex<float>> o; for (Cx v : mk.wave(m)) o.emplace_back(float(v.r), float(v.i)); return o; } catch (...) { return {}; }
}
}  // namespace avrx
