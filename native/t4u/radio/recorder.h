// SPDX-License-Identifier: GPL-2.0-only
// Keeps a run of banks without a hole in it, both antennas, 6 bytes a sample (the low 48 bits of the 8812BU's word:
// A I 0-11, A Q 12-23, B I 24-35, B Q 36-47). A lost, stale or restarted bank starts the run again. No radio in it.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
namespace rec {
constexpr size_t kBank = 8192, kBytes = 6;
struct Level { float rms[2]; float clip; };
inline int s12(uint64_t v) { return static_cast<int32_t>(static_cast<uint32_t>(v & 0xFFF) << 20) >> 20; }
inline Level level(const uint8_t *bank, size_t samples, size_t step = 16) {
  double s[2] = {0, 0}, e[4] = {0, 0, 0, 0}; size_t c = 0, n = 0;
  for (size_t i = 0; i < samples; i += step, n++) {
    uint64_t w; std::memcpy(&w, bank + 8 * i, 8);
    bool hot = false;
    for (int k = 0; k < 4; k++) { const int v = s12(w >> (12 * k)); s[k / 2] += double(v) * v; e[k] += v; hot |= v >= 2040 || v <= -2040; }
    c += hot;
  }
  Level l{};
  if (!n) return l;
  for (int a = 0; a < 2; a++) l.rms[a] = float(std::sqrt(std::max(0.0, (s[a] - (e[2 * a] * e[2 * a] + e[2 * a + 1] * e[2 * a + 1]) / double(n)) / double(n))));
  l.clip = float(c) / float(n);
  return l;
}
class Recorder {
public:
  enum State { Idle, Armed, Done };
  // Called while not Armed only.
  void arm(size_t banks) { _buf.assign(banks * kBank * kBytes, 0); _want = banks; _have = 0; _retries = 0; _st = Armed; }
  void bank(const uint8_t *b, size_t samples, uint32_t gen, uint64_t seq, uint64_t gap, bool stale) {
    if (_st != Armed || samples != kBank) return;
    const bool broken = stale || (_have && (gap || gen != _gen || seq != _seq + 1));
    if (broken && _have) { _have = 0; _retries++; }
    if (stale) return;
    uint8_t *o = _buf.data() + _have * kBank * kBytes;
    for (size_t i = 0; i < kBank; i++) std::memcpy(o + 6 * i, b + 8 * i, 6);
    _gen = gen; _seq = seq;
    if (++_have == _want) _st = Done;
  }
  State state() const { return _st; }
  size_t have() const { return _have; }
  int retries() const { return _retries; }
  const std::vector<uint8_t> &data() const { return _buf; }
  void clear() { _st = Idle; std::vector<uint8_t>().swap(_buf); }
private:
  std::atomic<State> _st{Idle}; std::atomic<int> _retries{0};
  std::vector<uint8_t> _buf; size_t _want = 0; std::atomic<size_t> _have{0}; uint32_t _gen = 0; uint64_t _seq = 0;
};
} // namespace rec
