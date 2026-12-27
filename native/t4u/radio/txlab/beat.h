// SPDX-License-Identifier: GPL-2.0-only
// The capture loses about two banks at a steady beat (some 249 banks, 102 ms). This learns the beat from the gaps seen, among gaps that come at random,
// and says when the next one is due. All in banks since the start of the capture.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
namespace avrx {
struct Beat {
  double period = 248.7, base = 0; int hits = 0; // base: the last beat, smoothed; hits: how sure
  std::deque<int64_t> recent;
  void reset() { recent.clear(); hits = 0; }
  void gap(int64_t first) { // the first bank that is missing
    if (hits > 0) {
      const double k = std::round((double(first) - base) / period), e = double(first) - base - k * period;
      if (k >= 1 && std::abs(e) < 2.6) { base += k * period + .35 * e; if (k < 4) period = std::clamp(period + .04 * e / k, 247., 252.); hits = std::min(hits + 1, 12); }
      else if (k >= 5) hits = 0; // five beats without a gap: it has gone, or moved
    }
    recent.push_back(first); if (recent.size() > 24) recent.pop_front();
    for (double P : {248.7, 250.}) if (hits <= 0) for (size_t a = recent.size(); a-- > 0 && hits <= 0;) { // four gaps in step with this one start the beat
      int n = 0; for (int64_t g : recent) { const double d = double(recent[a] - g), k = std::round(d / P); if (k >= 1 && k <= 5 && std::abs(d - k * P) < 1.2 + .4 * k) n++; }
      if (n >= 3) { base = double(recent[a]); period = P; hits = 3; }
    }
  }
  // Whether a beat falls on the banks from a up to b (margin on both sides for the wobble).
  bool on(double a, double b) const {
    if (hits < 3) return false; const double k = std::max(1., std::ceil((a - 2.7 - base) / period)); if (k > 6) return false; const double at = base + k * period; return at < b + .7;
  }
};
} // namespace avrx
