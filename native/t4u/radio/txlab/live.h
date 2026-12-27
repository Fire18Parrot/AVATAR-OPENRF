// SPDX-License-Identifier: GPL-2.0-only
// Decoded blocks in, HEVC pictures out. The order of the blocks after AVATAR-OPENRF's engine.cpp (Reorder), the pictures by its hevc_fill.h;
// other sizes than 720p go out as they come.
#pragma once
#include <functional>
#include <map>
#include <set>
#include "hevc_fill.h"
#include "sps.h"
#include "vtx_sets.h"
namespace avrx {
struct LiveVideo {
  struct Rec { Bytes d; bool full; int64_t pos; }; // pos: when it was on the air
   std::map<int64_t, Rec> w; int64_t next = -1, top = -1; static constexpr int depth = 14;
  uint64_t got = 0, dup = 0, lost = 0, bytes = 0, raw_pics = 0, jumps = 0; std::set<int> olds; /* the old numbers since the last new block */ int dups = 0, width = 1280, height = 720; bool plain = false; std::function<void(const Bytes &)> out; StreamFixer fix; Bytes raw, tail;
  LiveVideo() { fix.sets(Bytes(kVtxSets, kVtxSets + sizeof kVtxSets)); fix.out = [this](const Bytes &b) { if (!plain && out) out(b); }; }
  uint64_t pictures() const { return plain ? raw_pics : fix.pics; }
  void restart() { w.clear(); next = top = -1; dups = 0; olds.clear(); raw.clear(); fix.reset(); }                     // a new link: the numbers start anew
  void take(const Rec &r) {
    got++; bytes += r.d.size(); sizes(r.d); if (!plain) { fix.push(r.d, r.full); return; }
    // other sizes: cut at each access unit's first slice or delimiter, nothing repaired
    raw.insert(raw.end(), r.d.begin(), r.d.end()); for (size_t i = 5; i + 6 < raw.size(); i++) if (!raw[i] && !raw[i + 1] && raw[i + 2] == 1) { const int t = raw[i + 3] >> 1 & 63; const bool start = t == 32 || (t == 39 && !(raw[4] >> 1 == 32)) || (t < 32 && (raw[i + 5] & 0x80) && slices(i)); if (start) { const size_t e = i && !raw[i - 1] ? i - 1 : i; raw_pics++; if (out) out(Bytes(raw.begin(), raw.begin() + long(e))); raw.erase(raw.begin(), raw.begin() + long(e)); i = 5; } }
    if (raw.size() > 2u << 20) raw.clear();
  }
  // true if this one was new. full: the block had no room left.
  bool push(int seq, Bytes d, bool full, int64_t pos = INT64_MAX) {
    int64_t u = top < 0 ? seq : top + int8_t(uint8_t(seq - int(top & 255))); if (next < 0) next = u; if (u < next || w.count(u)) { dup++; dups++; olds.insert(seq); if (olds.size() < 12) return false; restart(); jumps++; next = u = seq; }   // many different ones and nothing new: the VTX has started anew. (The same four over and over: it only does not hear us.)
    dups = 0; olds.clear(); if (u > top) top = u; w[u] = {std::move(d), full, pos};
    drain(INT64_MIN); return true;
  }
  // Hands on what is in order. A missing block is lost when 14 newer ones are there, or at once when everything that was on the air before `done` has been decoded.
  void drain(int64_t done) {
    while (!w.empty()) { auto it = w.begin(); if (it->first != next) { if (top - next < depth && it->second.pos >= done) break; lost += uint64_t(it->first - next); fix.gap(); raw.clear(); next = it->first; } take(it->second); w.erase(it); next++; }
  }
private:
  bool slices(size_t to) const { for (size_t k = 0; k + 5 < to; k++) if (!raw[k] && !raw[k + 1] && raw[k + 2] == 1 && (raw[k + 3] >> 1 & 63) < 32) return true; return false; }
  void sizes(const Bytes &d) {                                                  // a parameter set in the stream: another picture size?
    for (size_t i = 0; i + 30 < d.size(); i++) if (!d[i] && !d[i + 1] && d[i + 2] == 1 && (d[i + 3] >> 1 & 63) == 33) { size_t e = i + 3; while (e + 3 < d.size() && !(d[e] == 0 && d[e + 1] == 0 && d[e + 2] <= 1)) e++; std::vector<uint8_t> n{0, 0, 0, 1}; n.insert(n.end(), d.begin() + long(i) + 3, d.begin() + long(e)); int a = 0, b = 0; if (sps_size(n, a, b) && (a != width || b != height)) { width = a; height = b; plain = !(a == 1280 && b == 720); raw.clear(); } }
  }
};
} // namespace avrx
