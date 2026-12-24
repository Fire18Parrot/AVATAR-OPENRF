// SPDX-License-Identifier: GPL-2.0-only
// LOCAL TOOL: receive-only burst capture for the RTL8812EU. One bring-up, then one command per stdin line:
//   <MHz> <igi> <shots> <file>
// Each shot = 16384 contiguous 20 MS/s LA words (both antennas); the last kTrim are not valid.
// File: raw little-endian u64, shots back to back. One JSON line per command on stdout.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>
#include "logger.h"
#include "session.h"
#include "stream_cu.h"
using namespace wsdr;

int main() {
  const bool full = std::getenv("AV_FULL") != nullptr; // 32768-sample shots
  const size_t banks = full ? 4 : 2, bytes = banks * 0x10000;
  OpenOpts o;
  o.pid = kPid8812eu; o.channel = 147; o.thermal_track = false;
  Session s(std::make_shared<Logger>());
  try { s.open(o); } catch (const std::exception &e) { std::fprintf(stderr, "open failed: %s\n", e.what()); return 3; }
  s.reg().set_cap(4);
  std::printf("AV-READY\n"); std::fflush(stdout);
  int mhz, igi; unsigned shots; char path[1024]; int cur = 5735;
  while (std::scanf("%d %d %u %1023s", &mhz, &igi, &shots, path) == 4) {
    StreamStats st; size_t n = 0; double worst = 0;
    std::vector<uint8_t> buf; buf.reserve(size_t(shots) * bytes);
    try {
      if (mhz != cur) { s.tune((mhz - 5000) / 5); cur = mhz; }
      StreamCfg c;
      c.la.rate_sel = 2; c.la.igi = igi; c.la.no_cca = true;
      c.gapped = c.gapped2 = true; c.gapped3 = c.la.full = full; c.guard_us = -2; c.depth = 128;
      Stream8822c str(s, c);
      st = str.run([&](const uint8_t *b, const BankInfo &bi) {
        buf.insert(buf.end(), b, b + 0x10000);
        if (bi.bank == 0) worst = std::max(worst, bi.late_us);
        return ++n < size_t(shots) * banks;
      });
    } catch (const std::exception &e) { st.error = e.what(); }
    if (full) // time order: the lower half of the ring first
      for (size_t i = 0; i + bytes <= buf.size(); i += bytes)
        std::rotate(buf.begin() + i, buf.begin() + i + bytes / 2, buf.begin() + i + bytes);
    if (FILE *f = std::fopen(path, "wb")) {
      std::fwrite(buf.data(), 1, buf.size() / bytes * bytes, f); std::fclose(f);
    } else st.error = "cannot write";
    std::printf("AV-DONE {\"mhz\":%d,\"igi\":%d,\"shots\":%zu,\"stale\":%u,\"strays\":%u,\"late_us\":%.1f,\"wall_s\":%.3f,\"alive\":%d,\"error\":\"%s\"}\n",
                mhz, igi, n / banks, st.stale, st.strays, worst, st.wall_s, s.reg().alive() ? 1 : 0, st.error.c_str());
    std::fflush(stdout);
  }
  return 0;
}
