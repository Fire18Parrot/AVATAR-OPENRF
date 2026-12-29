// fill_check: hevc_fill.h must never pass on a cut parameter set, wherever the records end. No files, no radio.
//   g++ -std=c++20 -O2 -Inative/avatar native/tools/fill_check.cpp -o fill_check && ./fill_check
#include "hevc_fill.h"
using namespace avrx;
// The picture is made up: only headers and lengths matter here. 19 key slice, 1 other slice, 32 to 34 parameter sets, 40 SEI (H.265).
static Bytes nal(int type, size_t n, uint8_t fill) { Bytes b{0, 0, 0, 1, uint8_t(type << 1), 1}; b.insert(b.end(), n, fill); return b; }
static Bytes slice(bool key, int row, int poc) {
  // 20 blocks of 64 pixels in a row at 1280.
  BitW w; w.u(!row, 1); if (key) w.u(0, 1); w.ue(0); if (row) { w.u(0, 1); w.u(uint32_t(row * 20), 8); }
  if (key) w.ue(2); else { w.ue(1); w.u(uint32_t(poc), 8); w.u(1, 1); w.u(0, 1); }
  w.u(1, 1); Bytes b = nal(key ? 19 : 1, 0, 0); b.insert(b.end(), w.b.begin(), w.b.end()); b.resize(b.size() + 150, 0x5a); return b; }
static void add(Bytes &o, const Bytes &x) { o.insert(o.end(), x.begin(), x.end()); }
static bool has(const Bytes &a, const Bytes &x) { return std::search(a.begin(), a.end(), x.begin(), x.end()) != a.end(); }
int main() {
  const Bytes v = nal(32, 33, 0x11), s = nal(33, 44, 0x22), p = nal(34, 5, 0x33), sei = nal(40, 8, 0x44); Bytes all;
  for (int g = 0; g < 3; g++) for (int k = 0; k < 4; k++) { if (!k) { add(all, v); add(all, s); add(all, p); } for (int r = 0; r < 12; r++) add(all, slice(!k, r, k)); add(all, sei); }
  int bad = 0, runs = 0;
  // 2240 = one record of the usual kind, the next two double and three times that; 1500 fits nothing on purpose.
  for (size_t len : {2240, 4480, 6720, 1500}) for (size_t from = 1; from <= len; from++) {       // records of len bytes, the first one shorter: every way to cut
    StreamFixer f; int pics = 0, keys = 0, cut = 0;
    f.out = [&](const Bytes &a) { pics++; bool key = false, ps = false; for (size_t i = 0; i + 4 < a.size(); i++) if (!a[i] && !a[i + 1] && a[i + 2] == 1) { const int t = a[i + 3] >> 1; key |= t == 19; ps |= t == 33; } keys += key; if (ps && !(has(a, v) && has(a, s) && has(a, p))) cut++; };
    int seq = 0; for (size_t i = 0; i < all.size();) { const size_t n = std::min(i ? len : from, all.size() - i); f.push(uint32_t(seq) * 8954u, seq & 255, Bytes(all.begin() + long(i), all.begin() + long(i + n))); i += n; seq++; }
    f.flush(); runs++; if (cut || pics != 12 || keys != 3) { if (bad++ < 3) std::printf("records of %zu, first %zu: %d pictures (12), %d key (3), %d with cut parameter sets\n", len, from, pics, keys, cut); } }
  std::printf("%d of %d ways to cut the stream went wrong\n", bad, runs); return bad != 0;
}
