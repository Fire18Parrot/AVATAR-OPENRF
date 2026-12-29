// SPDX-License-Identifier: GPL-2.0-only
// beacon_iq [-c MHz] [-g goggles-ID] [-v VTX-ID] [-m rate step] search|connected N out.cf32: beacon number N as 32-bit float I/Q at 5.6 MS/s, for radios with an I/Q transmitter. Calculates only, sends nothing.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include "beacongen.h"
int main(int c, char **v) {
  avrx::BeaconPlan p; p.mcs = 2;
  for (int o; (o = getopt(c, v, "c:g:v:m:")) != -1;) switch (o) { case 'c': p.channel_mhz = std::atoi(optarg); break; case 'g': p.goggles = uint32_t(std::strtoul(optarg, nullptr, 16)); break; case 'v': p.vtx = uint32_t(std::strtoul(optarg, nullptr, 16)); break; case 'm': p.mcs = std::atoi(optarg); break; default: return 2; }
  if (c - optind != 3) { std::fprintf(stderr, "beacon_iq [-c MHz] [-g ID] [-v ID] [-m step] search|connected N out.cf32\n"); return 2; }
  const bool s = !std::strcmp(v[optind], "search"); const int n = std::atoi(v[optind + 1]);
  // 150 searching beacons come before the connected ones in the prepared set, so those count from there (native/avatar/beacongen.h).
  const auto w = avrx::beacon_wave(avrx::beacon_message(p, s ? avrx::BeaconKind::Search : avrx::BeaconKind::Connected, n, s ? 0 : n - 150)); if (w.empty()) { std::fprintf(stderr, "bad channel\n"); return 1; }
  FILE *f = std::fopen(v[optind + 2], "wb"); if (!f || std::fwrite(w.data(), 8, w.size(), f) != w.size() || std::fclose(f)) { std::perror("write"); return 1; }
  // 7163.055 us: an earlier measured value of the VTX's frame; the receiver follows the VTX anyway. + 2.5 MHz: the beacon beside the video [M].
  std::printf("%zu samples, send every 7163.055 us at %.1f MHz\n", w.size(), p.channel_mhz + 2.5);
}
