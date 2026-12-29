// avrx_file [-j threads] [-n shot_words] tables.bin capture.u64 [outdir] : offline decode, one line per block
#include "decoder.h"
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <unistd.h>
using namespace avrx;
int main(int argc, char **argv) {
  // 32768 words: the size of one capture as the tools write it. 999: no known frequency shift, search all.
  int mix = 0, j = 8, W = 32768, o, lock = 999; while ((o = getopt(argc, argv, "j:n:s:m:")) != -1) (o == 'm' ? mix : o == 'j' ? j : o == 's' ? lock : W) = std::atoi(optarg);
  if (argc - optind < 2 || j < 1 || W < 8192) { std::fprintf(stderr, "usage: avrx_file [-j N] [-n words] tables.bin capture.u64 [outdir]\n"); return 2; }
  Tables T(argv[optind]); FILE *f = std::fopen(argv[optind + 1], "rb"); if (!f) { std::perror("open"); return 1; }
  std::fseek(f, 0, SEEK_END); const size_t n = size_t(std::ftell(f)) / 8 / W; std::rewind(f); std::vector<uint64_t> d(n * W);
  if (std::fread(d.data(), 8, d.size(), f) != d.size()) return 1; std::fclose(f);
  std::vector<std::unique_ptr<Decoder>> D; for (int i = 0; i < j; i++) D.push_back(std::make_unique<Decoder>(T)), D.back()->lock_shift = lock, D.back()->mix20 = mix; if (getenv("QMEAN")) for (auto &d : D) { d->QMEAN = atof(getenv("QMEAN")); d->QCAP = atoi(getenv("QCAP")); d->MCAP = atoi(getenv("MCAP")); d->ITER = atoi(getenv("ITER")); d->EQ = atoi(getenv("EQ")); }
  std::vector<ShotResult> R(n); std::atomic<size_t> k{0}; std::vector<std::thread> th; const auto t0 = std::chrono::steady_clock::now();
  // - 64: the last words of a capture are not always valid [G].
  for (auto &q : D) th.emplace_back([&, p = q.get()] { for (size_t i; (i = k++) < n;) R[i] = p->shot(&d[i * W], W - 64); });
  for (auto &t : th) t.join();
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); size_t ok = 0, bl = 0, by = 0, sy = 0;
  for (size_t i = 0; i < n; i++) { sy += R[i].sync; for (auto &b : R[i].blocks) { bl++; ok += b.ok; by += b.rec.len;
    std::printf("shot %zu lay %d rows %d-%d shift %d cfo %.1f block %d sym %d words %d evm %.1f kurt %.2f seq %d len %d\n", i, R[i].layout, R[i].r0, R[i].r1, R[i].shift, R[i].cfo / 1e3, b.block, b.nsym, b.words, b.evm, R[i].kurt, b.rec.seq, b.rec.len);
    if (!b.rec.user.empty()) { std::printf("user %zu seq %d %zu ", i, b.rec.seq, b.rec.user.size()); for (uint8_t c : b.rec.user) std::printf("%02x", c); std::printf("\n"); }
    if (b.ok && argc - optind > 2) { char p[600]; std::snprintf(p, sizeof p, "%s/s%04zu_seq%d.bin", argv[optind + 2], i, b.rec.seq); if (FILE *g = std::fopen(p, "wb")) { std::fwrite(b.rec.data.data(), 1, b.rec.data.size(), g); std::fclose(g); } } } }
  std::fprintf(stderr, "%zu shots, %zu synced, %zu blocks, %zu records, %zu bytes; %.2f s on %d threads (%.0f blocks/s)\n", n, sy, bl, ok, by, s, j, bl / s);
}
