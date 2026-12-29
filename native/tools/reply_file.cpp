// reply_file [-m video_offset_MHz] [-n words_per_shot] [-c cut_words] [-1] [-j threads] [-t] capture.u64 ... : reads the VTX's first (BPSK) answer from recordings.
// g++ -std=c++20 -O2 -pthread reply_file.cpp -o reply_file      -1: first antenna only, -c: use only the first words of a shot, -t: time per capture. Same output as reply.py.
#include "../avatar/reply.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <unistd.h>
using namespace avrx;
int main(int argc, char **argv) {
  // 9 MHz: where the video lies in the captures this was written for.
  double off = 9e6; int W0 = 0, cut = 0, j = 4, o; bool one = false, tm = false;
  while ((o = getopt(argc, argv, "m:n:c:1j:t")) != -1) { if (o == 'm') off = std::atof(optarg) * 1e6; else if (o == 'n') W0 = std::atoi(optarg); else if (o == 'c') cut = std::atoi(optarg); else if (o == '1') one = true; else if (o == 'j') j = std::atoi(optarg); else if (o == 't') tm = true; else return 2; }
  if (optind >= argc || j < 1) { std::fprintf(stderr, "usage: reply_file [-m MHz] [-n words] [-c words] [-1] [-j N] [-t] capture.u64 ...\n"); return 2; }
  for (int a = optind; a < argc; a++) {
    // Files named full_... hold captures of 32768 words, the others 16384: a habit of this project's recordings.
    std::string tag = argv[a]; tag = tag.substr(tag.rfind('/') + 1); const int W = W0 ? W0 : tag.rfind("full_", 0) == 0 ? 32768 : 16384, use = cut ? std::min(cut, W - 64) : W - 64;
    FILE *f = std::fopen(argv[a], "rb"); if (!f) { std::perror(argv[a]); return 1; }
    std::fseek(f, 0, SEEK_END); const size_t n = size_t(std::ftell(f)) / 8 / W; std::rewind(f); std::vector<uint64_t> d(n * W); if (std::fread(d.data(), 8, d.size(), f) != d.size()) return 1; std::fclose(f);
    std::vector<std::optional<Reply>> R(n); std::vector<ReplyInfo> I(n); std::vector<double> T(n); std::atomic<size_t> k{0}; std::vector<std::thread> th;
    for (int t = 0; t < j; t++) th.emplace_back([&] { std::vector<std::complex<float>> x0(use), x1(use); auto s = [](uint64_t v) { return float(int32_t(uint32_t(v & 4095) << 20) >> 20); };
      for (size_t i; (i = k++) < n;) { for (int c = 0; c < use; c++) { const uint64_t w = d[i * W + c]; x0[c] = {s(w), s(w >> 12)}; x1[c] = {s(w >> 44), s(w >> 32)}; }
        const auto b = std::chrono::steady_clock::now(); R[i] = decode_reply(x0.data(), one ? nullptr : x1.data(), use, off, &I[i]); T[i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b).count(); } });
    for (auto &t : th) t.join();
    size_t sy = 0, bp = 0, rd = 0, id = 0; std::map<std::string, int> ids; std::vector<double> ts;
    // .5: more than half of the energy looks like BPSK [G].
    for (size_t i = 0; i < n; i++) { sy += I[i].sync; bp += I[i].bpsk > .5f; rd += I[i].blocks_read > 0; if (I[i].sync) ts.push_back(T[i]);
      if (R[i]) { id++; char b[40]; std::snprintf(b, sizeof b, "%08x,%08x", R[i]->goggles, R[i]->vtx); ids[b]++;
        std::printf("%s %zu vtx %08x goggles %08x quality %.3f state %d block %d rows %d prior %d layout %d copies %d cfo %.1f\n", tag.c_str(), i, R[i]->vtx, R[i]->goggles, R[i]->quality, I[i].state, I[i].block, I[i].rows, I[i].prior, I[i].layout, I[i].copies, I[i].cfo_hz / 1e3); } }
    std::printf("# %s shots %zu sync %zu bpsk %zu read %zu id %zu", tag.c_str(), n, sy, bp, rd, id); for (auto &[s, c] : ids) std::printf(" %s:%d", s.c_str(), c);
    if (tm && !ts.empty()) { std::sort(ts.begin(), ts.end()); std::printf(" ms p50 %.1f max %.1f", ts[ts.size() / 2], ts.back()); }
    std::printf("\n"); std::fflush(stdout);
  }
}
