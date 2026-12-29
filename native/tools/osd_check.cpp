// Offline test of osd.h. g++ -std=c++20 -fsanitize=address,undefined -Inative/avatar native/tools/osd_check.cpp
#include <cstdio>
#include <random>
#include <string>
#include "osd.h"
using V = std::vector<uint8_t>; static int fails = 0;
static void ok(bool b, const char *w) { if (!b) { fails++; std::printf("FAIL %s\n", w); } }
static V msp(uint8_t cmd, const V &p) { V f{'$', 'M', '>', uint8_t(p.size()), cmd}; uint8_t s = uint8_t(p.size() ^ cmd); for (uint8_t c : p) { f.push_back(c); s ^= c; } f.push_back(s); return f; }
static V str(int y, int x, int a, const std::string &t) { V p{3, uint8_t(y), uint8_t(x), uint8_t(a)}; p.insert(p.end(), t.begin(), t.end()); return msp(182, p); }
// 0xd5: check sum of MSP version 2 (CRC-8/DVB-S2).
static uint8_t crc(uint8_t c, uint8_t b) { c ^= b; for (int i = 0; i < 8; i++) c = uint8_t(c & 128 ? c << 1 ^ 0xd5 : c << 1); return c; }
struct Rec { int y, x, a; std::string t; };
// What the VTX really sends (fpv_sky_service, mspFcProcessReply 0x16532-0x16994): one $X> block per screen; 53, a counter, 0, then per text: length of all of it, row, column, attribute, text.
static V packed(const std::vector<Rec> &r, int count = 1) {
  V f{'$', 'X', '>', 0, 0xb6, 0, 0, 0, 53, uint8_t(count), 0}; for (auto &e : r) { f.push_back(uint8_t(e.t.size() + 4)); f.push_back(uint8_t(e.y)); f.push_back(uint8_t(e.x)); f.push_back(uint8_t(e.a)); f.insert(f.end(), e.t.begin(), e.t.end()); }
  const size_t n = f.size() - 8; f[6] = uint8_t(n); f[7] = uint8_t(n >> 8); uint8_t c = 0; for (size_t i = 3; i < f.size(); i++) c = crc(c, f[i]); f.push_back(c); return f; }
// 172 bytes: how much of the OSD the VTX puts into one message.
static void pieces(avrx::Osd &o, const V &f, size_t skip = 99) { for (size_t i = 0, k = 0; i < f.size(); i += 172, k++) if (k != skip) o.feed(&f[i], std::min<size_t>(172, f.size() - i)); }
static void vtx() {
  std::vector<Rec> r{{0, 0, 0, "TOP LEFT"}, {19, 50, 0x41, "END"}}; for (int y = 1; y < 19; y++) r.push_back({y, 5, 0, "A LONGER LINE OF TEXT, ROW " + std::to_string(y)}); const V f = packed(r); ok(f.size() > 600, "a block of several messages");
  { avrx::Osd o; pieces(o, f); auto s = o.screen(-1); ok(s.size() == 3 + 53 * 20 && s[1] == 53 && s[2] == 20, "packed: grid"); if (s.size() < 1063) return; ok(s[3] == 'T' && s[3 + 7] == 'T' && s[3 + 8] == 0, "packed: text"); ok(s[3 + 19 * 53 + 50] == ('E' | 1 << 8 | 1 << 15), "packed: page and blink"); ok(o.frames() == 1 && !o.bad(), "packed: count");
    pieces(o, packed({{0, 0, 0, "NEW"}}, 2)); s = o.screen(-1); ok(s[3] == 'N' && s[3 + 3] == 0 && s[3 + 19 * 53 + 50] == 0, "packed: a block replaces the screen"); }
  for (size_t lost = 0; lost < 4; lost++) { avrx::Osd o; pieces(o, f, lost); for (int k = 0; k < 3; k++) pieces(o, f); auto s = o.screen(-1); ok(s.size() == 1063 && s[3] == 'T', "packed: back after a lost message"); ok(o.frames() >= 2, "packed: at most one good block lost"); }
  { avrx::Osd o; V g = f; g[40] ^= 1; pieces(o, g); ok(!o.frames() && o.bad(), "packed: wrong checksum"); }
  { avrx::Osd o; const V a = msp(3, {1, 44, 0}); V m = a; m.insert(m.end(), f.begin(), f.end()); m.insert(m.end(), a.begin(), a.end()); pieces(o, m); ok(o.frames() == 3 && !o.bad(), "packed: between other messages"); }
  { avrx::Osd o; V z = packed({{0, 0, 0, "AB"}}); z[11] = 0; uint8_t c = 0; for (size_t i = 3; i + 1 < z.size(); i++) c = crc(c, z[i]); z.back() = c; pieces(o, z); z = packed({{0, 0, 0, "AB"}}); z[11] = 200; c = 0; for (size_t i = 3; i + 1 < z.size(); i++) c = crc(c, z[i]); z.back() = c; pieces(o, z); ok(o.frames() == 2, "packed: impossible record lengths"); }
  { avrx::Osd o; V g = f; g[7] = 15; o.feed(g.data(), 172, 1000); int n = 0; for (int k = 0; k < 8; k++) { const V h = packed({{0, 0, 0, "AB"}}); o.feed(h.data(), h.size(), 1100 + k * 300); n = o.frames(); } ok(n >= 6, "packed: a damaged length does not block for long"); }
  { avrx::Osd o; pieces(o, packed({{17, 40, 0, "LOW"}})); auto s = o.screen(-1); ok(s[1] == 53 && s[2] == 20, "packed: never 50 x 18"); }
  // Fixed starting values, so that every run tests the same blocks.
  std::mt19937 q(5); avrx::Osd o; for (int i = 0; i < 60000; i++) { std::vector<Rec> e; for (int k = int(q() % 12); k--;) e.push_back({int(q() % 256), int(q() % 256), int(q() % 256), std::string(q() % 60, char(q()))}); V g = packed(e, i); if (q() % 4 == 0) g[q() % g.size()] = uint8_t(q()); if (q() % 9 == 0) g.resize(q() % g.size()); if (!g.empty()) pieces(o, g, q() % 8); if (i % 7 == 0) o.screen(int(q() % 5)); }
  ok(o.frames() > 10000, "packed: random blocks");
}
int main() {
  vtx();
  V all; auto add = [&](const V &f) { all.insert(all.end(), f.begin(), f.end()); };
  add(msp(182, {2})); add(str(0, 0, 0, "HI")); add(str(19, 50, 0x41, "END")); add(msp(101, {1, 2, 3})); add(msp(182, {4}));
  for (size_t cut = 1; cut <= all.size(); cut++) { avrx::Osd o; for (size_t i = 0; i < all.size(); i += cut) o.feed(&all[i], std::min(cut, all.size() - i)); auto s = o.screen(-1);
    ok(s.size() == 3 + 53 * 20 && s[1] == 53 && s[2] == 20, "grid 53 x 20"); if (s.size() < 1063) return 1; ok(s[3] == 'H' && s[4] == 'I', "text"); ok(s[3 + 19 * 53 + 50] == ('E' | 1 << 8 | 1 << 15), "page and blink"); ok(o.frames() == 5 && !o.bad(), "frames"); ok(o.screen(s[0]).empty(), "unchanged"); }
  { avrx::Osd o; V f = str(1, 1, 0, "A"); f[6] ^= 1; o.feed(f.data(), f.size()); ok(o.bad() == 1 && !o.frames(), "wrong checksum"); o.feed(all.data(), all.size()); ok(o.frames() == 5, "goes on after an error"); }
  { avrx::Osd o; V f = msp(182, {2}); o.feed(f.data(), f.size()); f = str(0, 0, 0, "X"); o.feed(f.data(), f.size()); auto s = o.screen(-1); ok(s[3] == 0, "nothing before draw"); f = msp(182, {4}); o.feed(f.data(), f.size()); s = o.screen(-1); ok(s[3] == 'X' && s[1] == 30, "after draw, 30 x 16"); f = msp(182, {1}); o.feed(f.data(), f.size()); ok(o.screen(-1)[3] == 0, "release clears"); }
  { avrx::Osd o; V f = msp(182, {5, 0, 1}); o.feed(f.data(), f.size()); f = msp(182, {4}); o.feed(f.data(), f.size()); ok(o.screen(-1)[1] == 50, "50 x 18 from the options"); }
  std::mt19937 r(1); avrx::Osd o; for (int i = 0; i < 300000; i++) { V p(r() % 40); for (auto &c : p) c = uint8_t(r()); if (!p.empty()) p[0] = uint8_t(r() % 7); V f = msp(182, p); if (r() % 9 == 0) f[r() % f.size()] = uint8_t(r()); o.feed(f.data(), f.size()); if (i % 1000 == 0) o.screen(-1); }
  ok(o.frames() > 200000, "random frames"); std::printf(fails ? "%d failures\n" : "osd: all good\n", fails); return fails != 0;
}
