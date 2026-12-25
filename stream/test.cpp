// stream_test ASSETS SECONDS OUT.bin < raw I420 1280x720 : the video path at the real 7.163 ms beat, sends nothing. OUT: answers (72 for one antenna, 72 for two, the same for bind mode), then video packets
#include <algorithm>
#include <cmath>
#include <fstream>
#include "video.h"
int main(int c, char **v) { Live l(v[1], "-", 0x1900c3d4, 0x1900a1b2); std::this_thread::sleep_for(std::chrono::milliseconds(400)); std::ofstream o(v[3], std::ios::binary); for (bool pair : {false, true}) for (bool two : {false, true}) for (auto &a : l.answers(two, pair)) o.write((char *)a.data(), a.size()); auto t = std::chrono::steady_clock::now(); const long n = long(atof(v[2]) / .00716296); std::vector<uint8_t> f; for (long i = 0; i < n; i++) { std::this_thread::sleep_until(t + std::chrono::nanoseconds(7162960 * i)); if (l.take(f) && i < 700) o.write((char *)f.data(), f.size()); if (i % 279 == 278 || i == n - 1) printf("%ld pictures, %ld dropped, %ld bursts, %ld not ready in time, encoder %.1f ms, packet %.1f ms\n", long(l.npic), long(l.dropped), long(l.nburst), long(l.under), double(l.encms), double(l.pktms)); } fflush(stdout); if (l.dh) fflush(l.dh); if (l.dr) fflush(l.dr); _exit(0); }
