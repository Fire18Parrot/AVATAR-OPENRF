// SPDX-License-Identifier: GPL-2.0-only
// mkassets commands.bin out-folder: writes beacons.bin and commands.bin for the default IDs of beacongen.h. The command names and expected answers are taken from the given file. Sends nothing.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include "beacongen.h"
using V = std::vector<uint8_t>;
int main(int c, char **a) {
  if (c != 3) return 2;
  std::ifstream i(a[1], std::ios::binary); const V d((std::istreambuf_iterator<char>(i)), {}); size_t p = 0; const std::string o = a[2]; std::ofstream b(o + "/beacons.bin", std::ios::binary);
  for (auto &k : avrx::make_link_beacons({}, 4)) b.write(reinterpret_cast<const char *>(k.data()), long(k.size()));
  std::ofstream g(o + "/commands.bin", std::ios::binary); int n = 0;
  auto u16 = [&]() -> size_t { if (p + 2 > d.size()) std::exit(1); p += 2; return d[p - 2] | d[p - 1] << 8; }; auto w16 = [&](size_t v) { g.put(char(v & 255)); g.put(char(v >> 8)); };
  while (p < d.size()) {
    size_t l = u16(); const std::string name(d.begin() + long(p), d.begin() + long(p + l)); p += l; l = u16(); const std::string hex(d.begin() + long(p), d.begin() + long(p + l)); p += l; const size_t cnt = u16(); p += cnt * avrx::kBeaconBytes;
    // The message formats are explained in native/avatar/beacongen.cpp and engine.cpp.
    V u{0xff, 0x5a, 0x0f, 0, 0, 0, 0x20, 28}; for (size_t k = 0; k + 1 < hex.size(); k += 2) u.push_back(uint8_t(std::stoi(hex.substr(k, 2), nullptr, 16)));
    const size_t m = u.size() - 6; u[3] = uint8_t(m); u[4] = uint8_t(m >> 8); unsigned h = 0, s = 0; for (int k = 0; k < 5; k++) h += u[size_t(k)]; u[5] = uint8_t(h); for (size_t k = 6; k < u.size(); k++) s += u[k]; u.push_back(uint8_t(s)); u.push_back(uint8_t(s >> 8));
    // 10 bytes of a command fit into one beacon.
    if ((u.size() + 9) / 10 != cnt) { std::fprintf(stderr, "%s: length differs\n", name.c_str()); return 1; }
    w16(name.size()); g.write(name.data(), long(name.size())); w16(hex.size()); g.write(hex.data(), long(hex.size())); w16(cnt); n++;
    for (size_t k = 0, q = 0; k < u.size(); k += 10, q++) { const size_t t = std::min<size_t>(10, u.size() - k); V e{uint8_t(t << 2)}; e.insert(e.end(), u.begin() + long(k), u.begin() + long(k + t)); const V x = avrx::make_command_beacon({}, 256 + 3 * int(q), e, 1); if (x.size() != avrx::kBeaconBytes) return 1; g.write(reinterpret_cast<const char *>(x.data()), long(x.size())); } }
  std::fprintf(stderr, "%d commands\n", n); return 0;
}
