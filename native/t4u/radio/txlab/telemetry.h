// Messages in front of the video in each block: [total u16][length u16] then FF 5A 0F [len u16][sum8] payload [sum16]. Layout from the VTX firmware, checked on recordings.
// The same frame is used in both directions: engine.cpp builds what is taken apart here.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
namespace avrx {
using Bytes_ = std::vector<uint8_t>;
inline void user_messages(const Bytes_ &u, const std::function<void(const Bytes_ &)> &f) {
  // starts at 4: behind the two lengths. A wrong sum moves on by one byte only: the next frame may begin inside a damaged one
  for (size_t i = 4; i + 8 <= u.size();) {
    if (u[i] != 0xff || u[i + 1] != 0x5a || u[i + 2] != 0x0f) { i++; continue; }
    const size_t n = u[i + 3] | u[i + 4] << 8; unsigned h = 0, s = 0; for (int k = 0; k < 5; k++) h += u[i + k]; if ((h & 255) != u[i + 5] || i + 8 + n > u.size()) { i++; continue; }
    for (size_t k = 0; k < n; k++) s += u[i + 6 + k]; if ((s & 0xffff) == unsigned(u[i + 6 + n] | u[i + 7 + n] << 8)) f(Bytes_(u.begin() + i + 6, u.begin() + i + 6 + n)); i += 8 + n; }
}
inline std::string hexs(const Bytes_ &p) { std::string s; char b[3]; for (uint8_t c : p) { std::snprintf(b, 3, "%02x", c); s += b; } return s; }
// status message (20 0e, FF 5A header, FE ...): one readable line, empty if p is something else. Volt/degree/SNR formulas are the goggles' own.
// 20 0e = message with the VTX's status. 2 + 13: frame bytes before the status itself, which begins with fe [C]
inline std::string status_line(const Bytes_ &p) {
  if (p.size() < 2 + 13 + 60 || p[0] != 0x20 || p[1] != 0x0e || p[15] != 0xfe) return {};
  const uint8_t *d = &p[15]; auto be = [&](int i) { return d[i] << 8 | d[i + 1]; }; auto be4 = [&](int i) { return unsigned(be(i)) << 16 | unsigned(be(i + 2)); };
  // 18.162 V at 1023: voltage divider before the VTX's converter; 4825 and 777000: its temperature sensor; 64 = 0 dB. All read from the goggles' program
  // [C]
  char b[300]; std::snprintf(b, sizeof b, "volt %.2f temp %.1f snr %.1f err %d agc %d,%d,%d,%d standby %d armed %d down_khz %u up_khz %u", be(1) * 18.162 / 1023, (4825. * be(3) - 777000) / 1e4, be(5) ? 10 * std::log10(be(5) / 64.) : 0., d[7], d[8], d[9], d[10], d[11], d[12], d[13], be4(37), be4(33));
  return b;
}
} // namespace avrx
