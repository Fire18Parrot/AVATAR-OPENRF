// Picture size from an HEVC sequence parameter set (Annex B NAL unit with 4-byte start code).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace avrx {
inline bool sps_size(const std::vector<uint8_t> &n, int &w, int &h) {
  std::vector<uint8_t> b; for (size_t i = 6; i < n.size(); i++) if (!(n[i] == 3 && i >= 8 && !n[i - 1] && !n[i - 2])) b.push_back(n[i]);
  size_t p = 0; auto u = [&](int k) { uint32_t v = 0; while (k--) { v = v << 1 | (p / 8 < b.size() ? b[p / 8] >> (7 - p % 8) & 1u : 0u); p++; } return v; };
  auto ue = [&] { int z = 0; while (z < 31 && p / 8 < b.size() && !u(1)) z++; return (1u << z) - 1 + u(z); };
  u(4); const int sub = int(u(3)); u(1); p += 96; uint32_t f = 0; for (int i = 0; i < sub; i++) f = f << 2 | u(2); if (sub) p += size_t(2 * (8 - sub)); for (int i = sub - 1; i >= 0; i--) p += size_t((f >> (2 * i + 1) & 1) * 88 + (f >> (2 * i) & 1) * 8);
  ue(); const uint32_t c = ue(); if (c == 3) u(1); uint32_t x = ue(), y = ue(); if (u(1)) { const uint32_t sx = c == 1 || c == 2 ? 2 : 1, sy = c == 1 ? 2 : 1; const uint32_t l = ue(), r = ue(), t = ue(), o = ue(); x -= sx * (l + r); y -= sy * (t + o); }
  if (p > 8 * b.size() || x < 16 || y < 16 || x > 8192 || y > 8192) return false; w = int(x); h = int(y); return true;
}
} // namespace avrx
