// SPDX-License-Identifier: GPL-2.0-only
// Writes the HEVC pictures into a Matroska file with their real times. Everything is appended, so a recording that is cut off still plays.
// Element numbers: the Matroska standard (RFC 9559). hvcC: ISO/IEC 14496-15.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "sps.h"
namespace avrx {
// picture size from the parameter sets
inline void sets_size(const std::vector<uint8_t> &b, int &w, int &h) { for (size_t i = 0; i + 7 < b.size(); i++) if (!b[i] && !b[i + 1] && !b[i + 2] && b[i + 3] == 1 && (b[i + 4] >> 1 & 63) == 33) { size_t e = i + 5; while (e + 3 < b.size() && (b[e] || b[e + 1] || (b[e + 2] != 1 && b[e + 2]))) e++; if (e + 3 >= b.size()) e = b.size(); sps_size(std::vector<uint8_t>(b.begin() + long(i), b.begin() + long(e)), w, h); return; } }
class MkvWriter {
  using B = std::vector<uint8_t>; FILE *f_ = nullptr; B cluster_; int64_t t0_ = -1, ct_ = 0; uint64_t n_ = 0; bool bad_ = false; B sets_;
  // an ID's length is in its first bits, so it is written as it is, without leading zeros
  static void id(B &o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) if (v >> s) o.push_back(uint8_t(v >> s)); }
  // always 8 bytes for a size: wasteful, but simple to write and to read back
  static void size(B &o, uint64_t n) { o.push_back(1); for (int s = 48; s >= 0; s -= 8) o.push_back(uint8_t(n >> s)); }
  static void el(B &o, uint32_t i, const B &d) { id(o, i); size(o, d.size()); o.insert(o.end(), d.begin(), d.end()); }
  static void num(B &o, uint32_t i, uint64_t v) { B d; for (int s = 56; s >= 0; s -= 8) if (v >> s || !s) d.push_back(uint8_t(v >> s)); el(o, i, d); }
  static void str(B &o, uint32_t i, const std::string &s) { el(o, i, B(s.begin(), s.end())); }
  static std::vector<B> nals(const uint8_t *p, size_t n) {                     // Annex B -> units without start codes
    std::vector<B> o; size_t a = size_t(-1); auto end = [&](size_t e) { if (a == size_t(-1)) return; while (e > a && !p[e - 1]) e--; if (e > a) o.emplace_back(p + a, p + e); };
    for (size_t i = 0; i + 3 <= n; i++) if (!p[i] && !p[i + 1] && p[i + 2] == 1) { end(i); a = i + 3; i += 2; } end(n); return o; }
  static B hvcc(const std::vector<B> &u) {
    B sps; for (auto &x : u) if ((x[0] >> 1 & 63) == 33) { int z = 0; for (uint8_t c : x) { if (z >= 2 && c == 3) { z = 0; continue; } z = c ? 0 : z + 1; sps.push_back(c); } } if (sps.size() < 15) return {};
    // 12 bytes of profile and level are taken from the SPS; the rest says "not given". Only right for 8 bit 4:2:0, which is all the VTX sends [M]
    B o{1}; o.insert(o.end(), sps.begin() + 3, sps.begin() + 15); for (int c : {0xf0, 0, 0xfc, 0xfd, 0xf8, 0xf8, 0, 0, 0x0f, 3}) o.push_back(uint8_t(c));   // 4:2:0, 8 bit, lengths of 4 bytes
    for (int t : {32, 33, 34}) { B k; int m = 0; for (auto &x : u) if ((x[0] >> 1 & 63) == t) { m++; k.push_back(uint8_t(x.size() >> 8)); k.push_back(uint8_t(x.size())); k.insert(k.end(), x.begin(), x.end()); } o.push_back(uint8_t(0x80 | t)); o.push_back(uint8_t(m >> 8)); o.push_back(uint8_t(m)); o.insert(o.end(), k.begin(), k.end()); }
    return o; }
  void put(const B &b) { if (f_ && std::fwrite(b.data(), 1, b.size(), f_) != b.size()) bad_ = true; }
  void flush() { if (cluster_.empty()) return; B o; el(o, 0x1F43B675, cluster_); put(o); if (f_) std::fflush(f_); cluster_.clear(); }
public:
  ~MkvWriter() { close(); }
  bool open(const std::string &path, const std::vector<uint8_t> &sets, int w, int h) {
    // "x": never write over an existing recording
    close(); const B cp = hvcc(nals(sets.data(), sets.size())); if (cp.empty() || w < 16 || h < 16 || !(f_ = std::fopen(path.c_str(), "wbx"))) return false;
    B e, o; num(e, 0x4286, 1); num(e, 0x42F7, 1); num(e, 0x42F2, 4); num(e, 0x42F3, 8); str(e, 0x4282, "matroska"); num(e, 0x4287, 4); num(e, 0x4285, 2); el(o, 0x1A45DFA3, e);
    // unknown length: nothing has to be filled in at the end, so a file cut off by a dead battery still plays
    id(o, 0x18538067); o.push_back(1); o.insert(o.end(), 7, 0xff);             // segment of unknown length
    // 1000000 ns: times in ms
    B i; num(i, 0x2AD7B1, 1000000); str(i, 0x4D80, "avatar-openrx"); str(i, 0x5741, "avatar-openrx"); el(o, 0x1549A966, i);
    B v, t, k; num(v, 0xB0, uint64_t(w)); num(v, 0xBA, uint64_t(h)); num(t, 0xD7, 1); num(t, 0x73C5, 1); num(t, 0x83, 1); num(t, 0x9C, 0); str(t, 0x86, "V_MPEGH/ISO/HEVC"); el(t, 0x63A2, cp); el(t, 0xE0, v); el(k, 0xAE, t); el(o, 0x1654AE6B, k);
    put(o); t0_ = -1; n_ = 0; sets_ = sets; bad_ = false; return !bad_; }
  // One picture (Annex B) and when it came, in ms. The first must be a key frame. False: writing failed (disk full).
  bool add(const uint8_t *d, size_t len, bool key, int64_t ms) {
    if (!f_ || bad_) return false; if (t0_ < 0) { if (!key) return true; t0_ = ms; } ms -= t0_; if (ms < 0) ms = 0;
    // a new cluster at every key picture, so a player can jump there; 5 s at most, because a block's time has 16 bits (32 s)
    if (cluster_.empty() || key || ms - ct_ > 5000) { flush(); ct_ = ms; num(cluster_, 0xE7, uint64_t(ms)); }
    B b{0x81, uint8_t((ms - ct_) >> 8), uint8_t(ms - ct_), uint8_t(key ? 0x80 : 0)}; for (const B &u : nals(d, len)) { const uint32_t n = uint32_t(u.size()); for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(n >> s)); b.insert(b.end(), u.begin(), u.end()); }
    el(cluster_, 0xA3, b); n_++; return !bad_; }
  bool active() const { return f_ != nullptr; }
  const std::vector<uint8_t> &sets() const { return sets_; }
  uint64_t pictures() const { return n_; }
  void close() { flush(); if (f_) std::fclose(f_); f_ = nullptr; }
};
} // namespace avrx
