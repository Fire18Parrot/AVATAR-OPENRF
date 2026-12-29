// Avatar burst in the robust mode (BPSK, 2 copies, 560 bytes a block): three records -> 115200 samples at 22.4 MS/s. Tables from tables/mkburst.py.
// Labels: [M] measured on recordings or on goggles, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX). All positions and signs are in the
// tables, which come from tables/reply.py, the same rules the decoder uses.
#pragma once
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <fftw3.h>
struct Burst {
  using cf = std::complex<float>; int NH = 0, NA = 0; std::vector<uint64_t> lt; uint64_t p0[18]{}; std::vector<int> order, urow, ucar, pb, db; std::vector<uint8_t> wh, B, BA; std::vector<float> sg, sc, sg2, sc2; std::vector<int> pb2, db2; std::vector<uint8_t> ps[3]; fftwf_plan plan;
  explicit Burst(const std::string &fn) {
    FILE *f = std::fopen(fn.c_str(), "rb"); if (!f) { std::perror(fn.c_str()); std::exit(1); } auto rd = [&](auto &v, size_t n) { v.resize(n); if (std::fread(v.data(), sizeof v[0], n, f) != n) { std::fprintf(stderr, "short %s\n", fn.c_str()); std::exit(1); } };
    std::vector<int> n; rd(n, 1); NH = n[0]; std::vector<uint8_t> L, p; rd(L, 1152 * 1152); rd(p, 1152); rd(order, 2304); rd(wh, 4608); rd(urow, 9216); rd(ucar, 9216); rd(pb, 50 * 192); rd(sg, 50 * 192); rd(db, 50 * 1536); rd(sc, 50 * 1536); rd(B, size_t(NH) * 768); for (auto &q : ps) { rd(n, 1); rd(q, n[0]); } rd(n, 1); NA = n[0]; rd(BA, size_t(NA) * 768); rd(pb2, 50 * 192); rd(sg2, 50 * 192); rd(db2, 50 * 1536); rd(sc2, 50 * 1536); std::fclose(f);
    for (int i = 0; i < 1152; i++) p0[i >> 6] |= uint64_t(p[i]) << (i & 63); std::vector<uint64_t> col(1152 * 18, 0); for (int o = 0; o < 1152; o++) for (int i = 0; i < 1152; i++) if (L[size_t(o) * 1152 + i]) col[size_t(i) * 18 + (o >> 6)] |= 1ull << (o & 63);
    // Table of all 256 values of each input byte: the check bits are then 144 XORs instead of a product with a 1152 x 1152 matrix. A burst has to be
    // ready
    // every 7.163 ms.
    lt.assign(144 * 256 * 18, 0); for (int t = 0; t < 144; t++) for (int v = 1; v < 256; v++) { uint64_t *d = &lt[(size_t(t) * 256 + v) * 18]; const int b = __builtin_ctz(v); const uint64_t *x = &lt[(size_t(t) * 256 + (v & (v - 1))) * 18], *y = &col[size_t(t * 8 + b) * 18]; for (int i = 0; i < 18; i++) d[i] = x[i] ^ y[i]; }
    std::vector<cf> a(2048), b(2048); plan = fftwf_plan_dft_1d(2048, reinterpret_cast<fftwf_complex *>(a.data()), reinterpret_cast<fftwf_complex *>(b.data()), FFTW_BACKWARD, FFTW_ESTIMATE | FFTW_UNALIGNED);
  }
  // one record: number, message bytes, video bytes (together at most 560) -> 576 bytes on the air
  static void record(uint8_t *b, unsigned seq, const std::vector<uint8_t> &u, const std::vector<uint8_t> &v) {
    // 32 *: the offset of the video is given in units of 1/32 byte [M]. 5a ends the head.
    uint8_t body[560]{}; std::memcpy(body, u.data(), u.size()); std::memcpy(body + u.size(), v.data(), v.size()); const uint32_t n = uint32_t(32 * u.size()); const uint8_t h[8] = {uint8_t(seq), uint8_t(v.size() >> 8), uint8_t(v.size()), uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n), 0x5a};
    // The head is sent twice, in front of each half of the block; the receiver checks one against the other [M].
    std::memcpy(b, h, 8); std::memcpy(b + 8, body, 280); std::memcpy(b + 288, h, 8); std::memcpy(b + 296, body + 280, 280);
  }
  // X keeps the two copies of a bit 768 carriers apart, half the band: a fade seldom hits both [M: the VTX's own layout].
  void block(const uint8_t *b, float *X) const {   // -> 12 x 1536 of +-1
    uint8_t w[4608], c[2304]; for (int i = 0; i < 4608; i++) w[i] = (b[i >> 3] >> (7 - (i & 7)) & 1) ^ wh[i];
    for (int k = 0; k < 4; k++) { uint64_t p[18]; std::memcpy(p, p0, sizeof p); for (int t = 0; t < 144; t++) { unsigned v = 0; for (int j = 0; j < 8; j++) v |= unsigned(w[1152 * k + 8 * t + j]) << j; const uint64_t *d = &lt[(size_t(t) * 256 + v) * 18]; for (int i = 0; i < 18; i++) p[i] ^= d[i]; }
      std::memcpy(c, w + 1152 * k, 1152); for (int i = 0; i < 1152; i++) c[1152 + i] = p[i >> 6] >> (i & 63) & 1; for (int i = 0; i < 2304; i++) { const int u = 2304 * k + i; const float s = c[order[i]] ? 1.f : -1.f; X[urow[u] * 1536 + ucar[u]] = s; X[urow[u] * 1536 + ucar[u] + 768] = s; } }
  }
  void make(const uint8_t *r3, unsigned hdr, cf *out, bool answer = false, bool two = false) const {   // two: the layout for two antennas, sent by one (goggles that have not met a VTX since power-on read only this one)
      // [M] the packet that carries this ends before block 3 does, so nothing may depend on it.
      // r3: three records of 576 bytes; block 3 repeats block 2
    std::vector<float> X(48 * 1536); for (int j = 0; j < 3; j++) block(r3 + 576 * j, &X[size_t(j) * 12 * 1536]); std::memcpy(&X[36 * 1536], &X[24 * 1536], 12 * 1536 * 4); const uint8_t *hd = answer ? &BA[size_t(hdr % NA) * 768] : &B[size_t(hdr % NH) * 768]; std::vector<cf> F(2048), s(2048); const float g = 1 / std::sqrt(2048.f);
    for (int r = 0; r < 50; r++) { std::fill(F.begin(), F.end(), cf(0)); 
      // The first two symbols are the header, 384 bits written four times over the carriers [M]. Its meaning is not known, so recorded ones are used.
      if (!two) { for (int i = 0; i < 192; i++) F[pb[r * 192 + i]] = sg[r * 192 + i]; for (int i = 0; i < 1536; i++) F[db[r * 1536 + i]] = sc[r * 1536 + i] * (r < 2 ? 1.f - 2.f * hd[384 * r + i % 384] : X[size_t(r - 2) * 1536 + i]); }
      // Pilot side and sign by symbol: the same rule as in native/avatar/decoder.h, the other way round.
      else { const int p = r / 2, port = r % 2 == 0 ? p % 3 != 2 : p % 3 == 2, k = (r - 2) / 2; for (int i = 0; i < 192; i++) if ((pb2[r * 192 + i] & 1) == port) F[pb2[r * 192 + i]] = sg2[r * 192 + i]; const int src = r < 2 ? 0 : 2 * k + ((5 >> (k % 3) & 1) ^ port); const float a = r % 2 == 0 ? 1.f : r == 1 ? -1.f : /* the second header symbol is inverted too */ (k % 3 == 1 ? 1.f : -1.f) * (port ? -1.f : 1.f); for (int i = 0; i < 1536; i++) F[db2[r * 1536 + i]] = sc2[r * 1536 + i] * a * (r < 2 ? 1.f - 2.f * hd[384 * r + i % 384] : X[size_t(src) * 1536 + i]); }
      fftwf_execute_dft(plan, reinterpret_cast<fftwf_complex *>(F.data()), reinterpret_cast<fftwf_complex *>(s.data())); cf *o = out + size_t(r) * 2304; for (int i = 0; i < 2048; i++) s[i] *= g; std::memcpy(o, &s[1792], 256 * 8); std::memcpy(o + 256, s.data(), 2048 * 8); }
  }
};
