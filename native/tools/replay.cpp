// replay [-c MHz] [-v VTX-ID] [-b] assets-folder capture.u64 out.hevc [threads]: the app's engine over a recording, on the PC. Sends nothing.
// -c: the capture was made on (or shifted to) this channel; -v, -b: as if watching another VTX, or binding one. AV_FAST=1: as fast as the decoder can.
#include "engine.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unistd.h>
int main(int c, char **v) {
  avrx::RadioTarget t; for (int o; (o = getopt(c, v, "c:v:b")) != -1;) switch (o) { case 'c': t.channel_mhz = std::atoi(optarg); break; case 'v': t.vtx = uint32_t(std::strtoul(optarg, nullptr, 16)); break; case 'b': t.bind = true; break; default: return 2; }
  c -= optind - 1; v += optind - 1;
  if (c < 4) return 2; const std::string a = v[1]; FILE *o = std::fopen(v[3], "wb"); if (!o) return 1; int n = 0, k = 0, cf = 0;
  // 4 threads as in the app.
  avrx::Engine e({a + "/tables.bin", a + "/beacons.bin", a + "/commands.bin", c > 4 ? std::atoi(v[4]) : 4}, {[&](const uint8_t *d, size_t l, bool key, bool conf) { std::fwrite(d, 1, l, o); n += !conf; k += key; cf += conf; }, [](const std::string &s) { std::fprintf(stderr, "%s\n", s.c_str()); }});
  if (!e.start_replay(v[2], false, t)) { std::puts(e.status().c_str()); return 1; }
  for (std::string s;;) { std::this_thread::sleep_for(std::chrono::seconds(1)); s = e.status(); std::puts(s.c_str()); if (s.find("\"state\":\"replay\"") == std::string::npos) break; }
  // A recording cannot answer, so a command has to be refused.
  std::printf("command in a replay refused: %s\n", e.command("4:5") ? "NO" : "yes"); e.stop(); std::fclose(o); std::printf("pictures %d, key %d, parameter sets %d\n", n, k, cf);
}
