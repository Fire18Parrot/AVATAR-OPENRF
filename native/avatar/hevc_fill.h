// Turns decoded Avatar records into a complete HEVC stream: joins consecutive records, keeps whole slices, and
// fills every lost 64-line row (and every lost picture) with a synthesised "copy the previous picture" slice.
// Written for this VTX's 720p stream: one slice per CTU row, one reference, no tiles, 8-bit POC (checked on the SPS/PPS bytes).
// Key pictures (type 19/20): the picture counter restarts at 0, and a P row is not allowed there. One with lost rows is left out with all that follows, up to the next whole one.
// Input: records in order. Same code as rx/fixer.h of AVATAR-SBC-VRX. The PC and Android apps do not use this file (see Reorder and Pictures in engine.cpp); it is for decoders that cannot cope with gaps.
// Labels: [M] measured, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX). Numbers without one are from the H.265 standard (ITU-T H.265).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
namespace avrx {
using Bytes = std::vector<uint8_t>;
struct BitW { Bytes b; int n = 0; void u(uint32_t v, int k) { while (k--) { if (!(n & 7)) b.push_back(0); b.back() |= uint8_t(((v >> k) & 1) << (7 - (n & 7))); n++; } } void ue(uint32_t v) { v++; int l = 32 - __builtin_clz(v); u(0, l - 1); u(v, l); } };
struct BitR { const uint8_t *p; size_t n; size_t i = 0; bool bad = false;
  uint32_t u(int k) { uint32_t v = 0; while (k--) { if (i >= n * 8) { bad = true; return 0; } v = v << 1 | ((p[i >> 3] >> (7 - (i & 7))) & 1); i++; } return v; }
  uint32_t ue() { int z = 0; while (!u(1)) if (bad || ++z > 31) { bad = true; return 0; } return (1u << z) - 1 + u(z); } };

// CABAC encoder for the few syntax elements of a skipped row.
class Cabac {
  uint32_t low = 0, range = 510; int out = 0; bool first = true; BitW &w;
  struct Ctx { int s, m; };
  void bit(int b) { if (first) first = false; else w.u(uint32_t(b), 1); while (out) { w.u(uint32_t(!b), 1); out--; } }
  void renorm() { while (range < 256) { if (low < 256) bit(0); else if (low >= 512) { low -= 512; bit(1); } else { low -= 256; out++; } range <<= 1; low <<= 1; } }
public:
  explicit Cabac(BitW &w_) : w(w_) {}
  // 9.3.2.2: start state of a context from its table value and the QP.
  static Ctx init(int v, int qp) { const int pre = std::clamp((((v >> 4) * 5 - 45) * qp >> 4) + ((v & 15) << 3) - 16, 1, 126); return pre > 63 ? Ctx{pre - 64, 1} : Ctx{63 - pre, 0}; }
  void enc(Ctx &c, int b) {
    // The standard's rangeTabLps (range of the less probable symbol) and, below, transIdxLps (next state after it).
    static const uint8_t R[64][4] = {{128,176,208,240},{128,167,197,227},{128,158,187,216},{123,150,178,205},{116,142,169,195},{111,135,160,185},{105,128,152,175},{100,122,144,166},{95,116,137,158},{90,110,130,150},{85,104,123,142},{81,99,117,135},{77,94,111,128},{73,89,105,122},{69,85,100,116},{66,80,95,110},{62,76,90,104},{59,72,86,99},{56,69,81,94},{53,65,77,89},{51,62,73,85},{48,59,69,80},{46,56,66,76},{43,53,63,72},{41,50,59,69},{39,48,56,65},{37,45,54,62},{35,43,51,59},{33,41,48,56},{32,39,46,53},{30,37,43,50},{29,35,41,48},{27,33,39,45},{26,31,37,43},{24,30,35,41},{23,28,33,39},{22,27,32,37},{21,26,30,35},{20,24,29,33},{19,23,27,31},{18,22,26,30},{17,21,25,28},{16,20,23,27},{15,19,22,25},{14,18,21,24},{14,17,20,23},{13,16,19,22},{12,15,18,21},{12,14,17,20},{11,14,16,19},{11,13,15,18},{10,12,15,17},{10,12,14,16},{9,11,13,15},{9,11,12,14},{8,10,12,14},{8,9,11,13},{7,9,11,12},{7,9,10,12},{7,8,10,11},{6,8,9,11},{6,7,9,10},{6,7,8,9},{2,2,2,2}};
    static const uint8_t L[64] = {0,0,1,2,2,4,4,5,6,7,8,9,9,11,11,12,13,13,15,15,16,16,18,18,19,19,21,21,22,22,23,24,24,25,26,26,27,27,28,29,29,30,30,30,31,32,32,33,33,33,34,34,35,35,35,36,36,36,37,37,37,38,38,63};
    const uint32_t l = R[c.s][(range >> 6) & 3]; range -= l;
    if (b != c.m) { low += range; range = l; if (!c.s) c.m ^= 1; c.s = L[c.s]; } else if (c.s < 62) c.s++;
    renorm();
  }
  void term(int b) { range -= 2; if (b) { low += range; range = 2; renorm(); bit((low >> 9) & 1); w.u(((low >> 7) & 3) | 1, 2); } else renorm(); }
};

class StreamFixer {
public:
  // [M] this VTX: 1280 x 720 in blocks of 64: 20 columns, 12 rows, one slice per row.
  static constexpr int W = 20, H = 12;                                        // CTUs
  std::function<void(const Bytes &)> out;                                     // one access unit at a time
  uint64_t pics = 0, lost_pics = 0, rows = 0, got_rows = 0, resync = 0, odd = 0, heads = 0, head_ctus = 0, keys = 0, key_rows_lost = 0, held = 0, keys_bad = 0;
  // For a slice whose end was lost: the number of leading CTUs that are certain. Unset: cut slices are dropped.
  std::function<int(const Bytes &before, const Bytes &lead, const Bytes &head, int row)> probe;
  explicit StreamFixer(std::string cache = "") : cache_(std::move(cache)) {
    if (FILE *f = cache_.empty() ? nullptr : std::fopen(cache_.c_str(), "rb")) { ps_.resize(4096); ps_.resize(std::fread(ps_.data(), 1, ps_.size(), f)); std::fclose(f); }
    // The bodies of the copied rows never change, so they are made once: for every first column and for full and cut rows (the last row is only 16 lines
    // high,
    // hence four 16 x 16 blocks). 107, 197, 185: start values of split_cu_flag and cu_skip_flag for P slices. QP 26 must be the one that skip() writes.
    for (int k0 = 0; k0 < W; k0++) for (int r : {0, 1}) { BitW w; Cabac c(w); auto split = Cabac::init(107, 26); decltype(split) skip[2] = {Cabac::init(197, 26), Cabac::init(185, 26)};
      for (int x = k0, n = 0; x < W; x++) { for (int k = 0; k < (r ? 4 : 1); k++, n++) { c.enc(split, 0); c.enc(skip[n > 0], 1); } c.term(x == W - 1); }
      while (w.n & 7) w.u(0, 1);
      body_[k0][r] = w.b; }
  }
  bool ready() const { return !ps_.empty(); }
  void push(uint32_t arm5, int seq, const Bytes &d, bool full = false) {   // full: the record is filled to the brim, so what it ends with probably goes on in the next one
    // 40000: time in fifths of a us, so 8 ms, just more than one period.
    if (!(seq == ((last_ + 1) & 255) && uint32_t(arm5 - arm_) < 40000)) cut();   // a gap: only the start of the unfinished NAL is there
    last_ = seq; arm_ = arm5; buf_.insert(buf_.end(), d.begin(), d.end());
    // 1 MB without a start code is not video [G].
    size_t a = find(0); if (a == npos) { if (buf_.size() > 1 << 20) buf_.clear(); return; }
    for (size_t b; (b = find(a + 3)) != npos; a = b) nal(&buf_[a + 3], b - a - 3);
    // The suffix SEI (type 40) follows the last slice of every picture; a slice is only taken when the next start code is there (a cut slice makes the
    // hardware decoder read past its data and hang). A record that is not full and ends with that SEI finishes the picture at once. Only that one: parameter sets may go on in the next record, and a cut one spoils the next key picture and crashes the engine.
    const int lt = buf_.size() - a >= 6 ? buf_[a + 3] >> 1 : 1;
    if (!full && lt == 40) { nal(&buf_[a + 3], buf_.size() - a - 3); buf_.clear(); }
    else buf_.erase(buf_.begin(), buf_.begin() + long(a));
  }
  void flush() { finish(); }

private:
  static constexpr size_t npos = size_t(-1);
  struct Hdr { bool first; int addr, type, poc, rps; bool idr = false; };
  // 200 pictures: other VTX firmware may use rolling refresh and never send a key picture, as the first recordings did [M]; then rather a damaged
  // picture
  // than none.
  bool idr_ = false, need_key_ = true, had_key_ = false; int held_ = 0;   // a hardware decoder hangs on a picture whose reference is missing: start (again) with a key picture; a VTX that never sent one in 200 pictures gets everything through
  std::string cache_; Bytes ps_, body_[W][2], buf_, vps_, sps_; int last_ = -9; uint32_t arm_ = 0; int cur_ = -1; bool open_ = false; int rps_ = 0; Bytes row_[H], head_[H]; bool sent_ps_ = false;
  size_t find(size_t i) const { for (; i + 3 <= buf_.size(); i++) if (!buf_[i] && !buf_[i + 1] && buf_[i + 2] == 1) return i; return npos; }
  static bool parse(const uint8_t *p, size_t n, Hdr &h) {
    // 16 bytes are more than the slice header fields read here can take.
    BitR r{p + 2, std::min<size_t>(n - 2, 16)}; h.first = r.u(1); if (r.ue() != 0) return false; h.addr = 0;
    if (!h.first) { if (r.u(1)) return false; h.addr = int(r.u(8)); }
    // Pictures are counted with 8 bits (read from this VTX's SPS).
    h.type = int(r.ue()); h.poc = int(r.u(8)); if (!r.u(1)) return false; h.rps = int(r.u(1)); return !r.bad && h.type <= 2 && h.addr < W * H && h.addr % W == 0;
  }
  void cut() { if (probe && buf_.size() > 40 && find(0) == 0) nal(&buf_[3], buf_.size() - 3, true); buf_.clear(); }
  void nal(const uint8_t *p, size_t n, bool part = false) {
    while (!part && n && !p[n - 1]) n--;
    if (n < 4 || (p[0] & 0x81) || p[1] != 1) { odd++; return; }
    const int t = p[0] >> 1; if (part && t != 1) return;
    if (t == 32) { vps_.assign(p, p + n); return; } if (t == 33) { sps_.assign(p, p + n); return; }
    if (t == 34) { if (!vps_.empty() && !sps_.empty()) { Bytes s; for (const Bytes &x : {vps_, sps_, Bytes(p, p + n)}) add(s, x); if (s != ps_) { ps_ = s; sent_ps_ = false; if (FILE *f = cache_.empty() ? nullptr : std::fopen(cache_.c_str(), "wb")) { std::fwrite(s.data(), 1, s.size(), f); std::fclose(f); } } } return; }
    if (t == 40 && open_) finish();                                         // the picture is complete: show it now, not when the next one begins
    if (t > 31) return;
    Hdr h; const bool key = t == 19 || t == 20; if (key ? !parse_idr(p, n, h) : t != 1 || !parse(p, n, h)) { odd++; return; }
    if (key) { if (!open_ || !idr_ || !row_[h.addr / W].empty()) { finish(); cur_ = 0; open_ = idr_ = true; keys++; } }
    else if (open_ && idr_ && h.poc == 0) { odd++; return; }
    else if (!open_ && h.poc == cur_) { odd++; return; }
    else if (h.poc != cur_) {
      // ahead > 128: the number went backwards, so the counter began again.
      const int ahead = (h.poc - (cur_ < 0 ? h.poc - 1 : cur_)) & 255; if (ahead > 128 || ahead == 0) { finish(); resync++; need_key_ = true; held_ = 0; cur_ = h.poc; open_ = true; idr_ = false; rps_ = h.rps; (part ? head_ : row_)[h.addr / W].assign(p, p + n); return; }   // a key picture was lost: the counter restarted
      // 60 pictures [G]: up to there a gap is filled with copies, beyond it a copy says nothing any more.
      finish(); if (cur_ >= 0) { if (ahead > 60) { resync++; need_key_ = true; held_ = 0; } else for (int k = 1; k < ahead; k++) { cur_ = (cur_ + 1) & 255; open_ = true; idr_ = false; lost_pics++; finish(); } }
      cur_ = h.poc; open_ = true; idr_ = false;
    }
    rps_ = h.rps; (part ? head_ : row_)[h.addr / W].assign(p, p + n);
  }
  static bool parse_idr(const uint8_t *p, size_t n, Hdr &h) {
    BitR r{p + 2, std::min<size_t>(n - 2, 16)}; h.first = r.u(1); r.u(1); if (r.ue() != 0) return false; h.addr = 0;
    if (!h.first) { if (r.u(1)) return false; h.addr = int(r.u(8)); }
    h.type = int(r.ue()); h.poc = 0; h.rps = 0; h.idr = true; return !r.bad && h.type == 2 && h.addr < W * H && h.addr % W == 0;
  }
  static void add(Bytes &o, const Bytes &n) { o.insert(o.end(), {0, 0, 0, 1}); o.insert(o.end(), n.begin(), n.end()); }
  Bytes skip(int r, int x = 0) const { const bool first = !r && !x;
    // Every bit of this header must agree with the VTX's own PPS/SPS: reference sets, SAO, QP offset, loop filter. For another stream it would have to
    // be read
    // from there.
    BitW w; w.u(first, 1); w.ue(0); if (!first) { w.u(0, 1); w.u(uint32_t(r * W + x), 8); }
    w.ue(1); w.u(uint32_t(cur_), 8); w.u(1, 1); w.u(0, 1);                    // P, POC, reference set 0 = previous picture
    w.u(0, 1); w.u(0, 2); w.u(0, 1); w.ue(4); w.ue(0); w.u(1, 1);             // no temporal MVs, no SAO, 1 merge candidate, QP 26, filter across
    w.u(1, 1); while (w.n & 7) w.u(0, 1);
    Bytes raw = w.b; const Bytes &b = body_[x][r == H - 1]; raw.insert(raw.end(), b.begin(), b.end());
    // 00 00 0x would look like a start code, so a 03 goes in between (7.4.2).
    Bytes o{2, 1}; int z = 0; for (uint8_t c : raw) { if (z >= 2 && c <= 3) { o.push_back(3); z = 0; } o.push_back(c); z = c ? 0 : z + 1; } return o;
  }
  int good(int row) {
    Bytes before = ps_, lead; for (int r = 0; r < row; r++) add(lead, skip(r));
    const int c = cur_; cur_ = (cur_ + 255) & 255; for (int r = 0; r < H; r++) add(before, skip(r)); cur_ = c;
    return probe(before, lead, head_[row], row);
  }
  void finish() {
    if (!open_) return;
    open_ = false;
    // Parameter sets again with each key picture and about every second, for a viewer that joins later [G].
    if (ready()) { Bytes au; if (!sent_ps_ || idr_ || pics % 60 == 0) { au = ps_; sent_ps_ = true; }
      // An all-intra picture (reference set 1) must not get P rows that need a reference: its lost rows then come out wrong for one picture.
      for (int r = 0; r < H; r++) { rows++; if (!row_[r].empty()) { got_rows++; add(au, row_[r]); } else if (idr_) key_rows_lost++; else if (int k = head_[r].empty() ? 0 : good(r)) { heads++; head_ctus += uint64_t(k); add(au, head_[r]); if (k < W) add(au, skip(r, k)); } else add(au, skip(r)); }
      // A key picture with lost rows spoils every picture up to the next one and can crash a hardware decoder (the Radxa's read a wild address after one): leave all of them out, the last good picture stays on the screen.
      pics++; if (idr_) { bool whole = true; for (const auto &r : row_) whole &= !r.empty(); need_key_ = !whole; if (whole) { held_ = 0; had_key_ = true; } else keys_bad++; }
      if (!need_key_ || (!had_key_ && ++held_ > 200)) out(au); else held++; }
    for (auto &r : row_) r.clear();
    for (auto &r : head_) r.clear();
  }
};
} // namespace avrx
