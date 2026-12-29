// Offline. Appends commands to the app's commands.bin: mkcmd_extra commands.bin 5:0 31:1 ... (command:value). Same format and same packets as mkcmds.sh makes. Sends nothing.
#include <cstdio>
#include <string>
#include "beacongen.h"
using V = std::vector<uint8_t>;
int main(int c, char **a) {
  FILE *f = std::fopen(a[1], "ab"); if (!f) return 1; auto u16 = [&](size_t v) { std::fputc(int(v & 255), f); std::fputc(int(v >> 8), f); };
  for (int k = 2; k < c; k++) {
    // 20100: a number range of its own, so that these commands differ from those in the file. The VTX sends the number back.
    int cmd = 0, v = 0; if (std::sscanf(a[k], "%d:%d", &cmd, &v) != 2) return 1; const int seq = 20100 + k; V p{0xff, 0x5a, 0, uint8_t(cmd), uint8_t(seq), uint8_t(seq >> 8), 4, 0, 0, 0}, pl{uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    unsigned h = 0, s = 0; for (uint8_t b : p) h += b; for (uint8_t b : pl) s += b; p.push_back(uint8_t(h)); p.push_back(uint8_t(s)); p.push_back(uint8_t(s >> 8)); p.insert(p.end(), pl.begin(), pl.end());
    std::string hex; for (uint8_t b : p) { char t[3]; std::snprintf(t, 3, "%02x", b); hex += t; }
    // 0x20, 28: the same in every command of this kind; the VTX takes them so [M].
    const size_t n = p.size() + 2; V u{0xff, 0x5a, 0x0f, uint8_t(n), uint8_t(n >> 8)}; h = 0; for (uint8_t b : u) h += b; u.push_back(uint8_t(h)); u.push_back(0x20); u.push_back(28); u.insert(u.end(), p.begin(), p.end()); s = 0; for (size_t i = 6; i < u.size(); i++) s += u[i]; u.push_back(uint8_t(s)); u.push_back(uint8_t(s >> 8));
    std::fprintf(stderr, "%s %s\n", a[k], hex.c_str()); const std::string nm = a[k]; u16(nm.size()); std::fwrite(nm.data(), 1, nm.size(), f); u16(hex.size()); std::fwrite(hex.data(), 1, hex.size(), f); u16((u.size() + 9) / 10);
    for (size_t i = 0, q = 0; i < u.size(); i += 10, q++) { const size_t m = std::min<size_t>(10, u.size() - i); V e{uint8_t(m << 2)}; e.insert(e.end(), u.begin() + long(i), u.begin() + long(i + m)); const V x = avrx::make_command_beacon({}, 256 + 3 * int(q), e, 1); if (x.size() != 17813) return 1; std::fwrite(x.data(), 1, x.size(), f); } }
  return std::fclose(f);
}
