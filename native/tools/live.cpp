// The app's engine on the PC with the real adapter. SENDS beacons, at the lowest power unless -p is given: VTX with antenna and fan, goggles off.
// live [options] assets-folder out.hevc      out: file, fifo (a player that is too slow loses pictures, not the link) or - for a pipe
//   -c MHz   channel (default 5839; -l lists them)      -v ID   VTX ID, 8 hex digits (default 1900a1b2)
//   -g ID    goggles ID we call ourselves (default 1900c3d4); a VTX answers only the ID it was bound with
//   -b       bind: binds a VTX that is in bind mode (steps a to e, up to 3 minutes), then shows its picture. Prints BOUND <id> after step e only.
//   -L       listen only, sends nothing: goggles and VTX on and linked. Prints IDS <goggles> <vtx>, then ends
//   -G       do not look for goggles with our ID before sending (saves 2.5 s)
//   -S a     bind, but stop sending after step a (listens 60 s for answers); -S b: after step b, the VTX ID is read and nothing is changed in the VTX; also c, d
//   -s 0|1   VTX ID in the searching beacons: 0 = ffffffff, 1 = its own (default: 0 for the usual VTX on 5839, else 1)
//   -p 0,20  sending power, 0.25 dB a step above the lowest (default 0), a list goes on every 8 linked seconds; never above the adapter's calibrated level      -m  ask for more video      -M 0:0,4:3  the same with chosen patterns (Engine::ask), 9 linked seconds each
//   -t s     stop after s seconds (default: until Ctrl-C, or until the player closes)
//   -x CMD   send this command once there is telemetry, e.g. 4:5      -i   take commands from the keyboard, one per line; also more and less (video data)
//   -r NAME  record: NAME.mkv, and NAME-2.mkv and so on when the picture size changes
//   -2       use a second adapter as well, which only listens (its WiFi is gone meanwhile)
//   -d DEV   /dev/bus/usb/BBB/DDD, opened as Android does it (default: search the USB bus)      -q   status only when something changes
// COUNT=file: adds the packets sent to the number in that file, as avlive does.
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include "engine.h"
#include "mkv.h"
static std::atomic<bool> g_stop{false};
static std::string field(const std::string &s, const std::string &k) { size_t a = s.find("\"" + k + "\":"); if (a == std::string::npos) return {}; a += k.size() + 3; const bool q = s[a] == '"'; a += q; return s.substr(a, s.find_first_of(q ? "\"" : ",}", a) - a); }
// Pictures go to their own thread, so a slow player cannot hold up the radio; after a jam it goes on at a key frame.
struct Out {
  std::string path; std::mutex m; std::condition_variable c; std::deque<std::vector<uint8_t>> q; std::vector<uint8_t> sets; bool end = false, wait = false, stream = false; int lost = 0; std::thread t; std::string rec; avrx::MkvWriter mkv; int files = 0; std::vector<uint8_t> rsets; bool rfail = false;
  void record(const uint8_t *d, size_t n, bool key, bool conf) {
    if (rec.empty() || rfail) return; if (conf) { rsets.assign(d, d + n); return; } const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (key && (!mkv.active() || mkv.sets() != rsets)) { mkv.close(); int w = 0, h = 0; avrx::sets_size(rsets, w, h); std::string p; do p = rec + (files ? "-" + std::to_string(files + 1) : "") + ".mkv"; while (access(p.c_str(), F_OK) == 0 && ++files < 1000); files++; rfail = !mkv.open(p, rsets, w, h); std::fprintf(stderr, rfail ? "RECORDING FAILED %s\n" : "RECORDING %s\n", p.c_str()); }
    if (mkv.active() && !mkv.add(d, n, key, ms)) { rfail = true; mkv.close(); std::fprintf(stderr, "RECORDING FAILED, is the disk full?\n"); }
  }
  void put(const uint8_t *d, size_t n, bool key, bool conf) {
    // 120 pictures = 2 s [G].
    std::lock_guard l(m); if (conf) sets.assign(d, d + n); if (q.size() > 120) { lost += int(q.size()); q.clear(); wait = true; }
    // 46 01 50: an "access unit delimiter" (H.265). Without it a player waits for the next picture before it shows this one.
    if (wait && !conf) { if (!key) { lost++; return; } wait = false; q.push_back(sets); } q.emplace_back(d, d + n); static const uint8_t aud[] = {0, 0, 0, 1, 0x46, 1, 0x50}; if (stream && !conf) q.back().insert(q.back().end(), aud, aud + 7); c.notify_one();   // the mark lets a player show the picture at once
  }
  void run() {
    int fd = path == "-" ? dup(1) : -1; while (fd < 0 && !g_stop) { fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NONBLOCK, 0644); if (fd < 0 && errno != ENXIO) break; if (fd < 0) std::this_thread::sleep_for(std::chrono::milliseconds(50)); }   // a fifo waits for its reader
    if (fd < 0) { if (!g_stop) std::perror("video output"); g_stop = true; return; } { const int fl = fcntl(fd, F_GETFL); fcntl(fd, F_SETFL, fl | O_NONBLOCK); }   // a stuck player must not keep us from ending
    struct stat st {}; { std::lock_guard l(m); stream = !(fstat(fd, &st) == 0 && S_ISREG(st.st_mode)); }
    std::unique_lock l(m); for (;;) { c.wait(l, [&] { return end || !q.empty(); }); if (q.empty()) break; auto b = std::move(q.front()); q.pop_front(); l.unlock(); size_t a = 0; while (a < b.size()) { const ssize_t k = write(fd, &b[a], b.size() - a); if (k <= 0) { if (k < 0 && errno == EINTR) continue; if (k < 0 && errno == EAGAIN) { pollfd w{fd, POLLOUT, 0}; const int r = poll(&w, 1, 1000); if (r > 0 || !g_stop) continue; } break; } a += size_t(k); } l.lock(); if (a < b.size()) { std::fprintf(stderr, "player closed\n"); g_stop = true; break; } }
    close(fd);
  }
};
int main(int c, char **v) {
  std::string rec; avrx::RadioTarget t; int secs = 0; std::vector<int> steps; std::vector<std::array<int, 3>> asks; size_t an = 0; int asince = 0; bool more = false; size_t step = 0; int since = 0; std::string cmd, dev; bool keys = false, quiet = false;
  for (int o; (o = getopt(c, v, "c:v:g:bS:s:t:x:id:qlp:mM:r:2LG")) != -1;) switch (o) {
    case 'c': t.channel_mhz = std::atoi(optarg); break; case 'v': { char *e = nullptr; t.vtx = uint32_t(std::strtoul(optarg, &e, 16)); if (*e || e - optarg != 8) { std::fprintf(stderr, "a VTX ID has 8 hex digits\n"); return 2; } } break; case 'b': t.bind = true; break; case 'L': t.listen = true; break; case 'G': t.guard = false; break; case 'S': t.bind = true; t.bind_until = *optarg; if (*optarg < 'a' || *optarg > 'e' || optarg[1]) { std::fprintf(stderr, "-S a, b, c or d\n"); return 2; } break; case 's': t.own_search = *optarg != '0'; break; case 't': secs = std::atoi(optarg); break; case 'x': cmd = optarg; break; case 'i': keys = true; break; case '2': t.second = true; break; case 'd': dev = optarg; break; case 'q': quiet = true; break;
    case 'p': for (char *a = std::strtok(optarg, ","); a; a = std::strtok(nullptr, ",")) steps.push_back(std::atoi(a)); break; case 'm': more = true; break; case 'r': rec = optarg; break; case 'M': for (char *a = std::strtok(optarg, ","); a; a = std::strtok(nullptr, ",")) { int x = 0, y = 0, z = 4; std::sscanf(a, "%d:%d:%d", &x, &y, &z); asks.push_back({x, y, z}); } break;
    case 'g': { char *e = nullptr; t.goggles = uint32_t(std::strtoul(optarg, &e, 16)); if (*e || e - optarg != 8 ) { std::fprintf(stderr, "a goggles ID has 8 hex digits\n"); return 2; } } break;
    case 'l': for (auto &p : avrx::channels()) std::printf("%d  WiFi centre %d, beacon %+.1f, video %+.0f MHz%s\n", p.channel_mhz, p.wifi_centre_mhz, p.beacon_off_hz / 1e6, p.video_off_hz / 1e6, p.extra ? "  (extra: check the local rules)" : ""); return 0;
    default: std::fprintf(stderr, "live [-c MHz] [-v ID] [-g ID] [-b] [-S step] [-s 0|1] [-t seconds] [-x command] [-i] [-d device] [-q] [-l] assets-folder out.hevc|fifo|-\n"); return 2; }
  if (c - optind != 2) { std::fprintf(stderr, "live [-c MHz] [-v ID] [-g ID] [-b] [-S step] [-s 0|1] [-t seconds] [-x command] [-i] [-d device] [-q] [-l] assets-folder out.hevc|fifo|-\n"); return 2; }
  const std::string a = v[optind]; Out o; o.rec = rec; o.path = v[optind + 1]; int fd = -1; if (!dev.empty() && (fd = open(dev.c_str(), O_RDWR)) < 0) { std::perror("adapter"); return 1; }
  std::signal(SIGINT, [](int) { g_stop = true; }); std::signal(SIGTERM, [](int) { g_stop = true; }); std::signal(SIGHUP, [](int) { g_stop = true; }); std::signal(SIGPIPE, SIG_IGN); std::atomic<int> n{0}; FILE *say = stderr;
  int code = 0; { avrx::Engine e({a + "/tables.bin", a + "/beacons.bin", a + "/commands.bin", 4}, {[&](const uint8_t *d, size_t l, bool key, bool conf) { o.record(d, l, key, conf); o.put(d, l, key, conf); n += !conf; }, [&](const std::string &s) { std::fprintf(say, "LOG %s\n", s.c_str()); }});
    e.quality(more); if (!e.start_radio(fd, t)) { std::fprintf(stderr, "%s\n", field(e.status(), "error").c_str()); return 1; } o.t = std::thread([&] { o.run(); });
    std::string s, was, cs; bool bound = false; const auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; !g_stop && (secs <= 0 || std::chrono::steady_clock::now() - t0 < std::chrono::seconds(secs)); k++) {
      // 100 ms: keyboard; every tenth time (1 s) the status.
      std::this_thread::sleep_for(std::chrono::milliseconds(100)); if (keys) { pollfd p{0, POLLIN, 0}; char b[100]; if (poll(&p, 1, 0) > 0) { if (!std::fgets(b, sizeof b, stdin)) keys = false; else { std::string w(b); while (!w.empty() && uint8_t(w.back()) <= 32) w.pop_back(); if (w == "more" || w == "less") e.quality(w == "more"); else if (!w.empty()) std::fprintf(say, "command %s %s\n", w.c_str(), e.command(w) ? "is being sent" : "refused"); } } }
      if (k % 10) continue; if (!asks.empty() && field(e.status(), "link") == "true" && asince++ % 9 == 0 && an < asks.size()) { std::fprintf(say, "ASK %d:%d:%d\n", asks[an][0], asks[an][1], asks[an][2]); e.ask(asks[an][0], asks[an][1], asks[an][2]); an++; }   // 9 linked seconds each
      if (!steps.empty() && field(e.status(), "link") == "true" && since++ % 8 == 0 && step < steps.size()) e.power(steps[step++]);   // 8 linked seconds each
      s = e.status(); const std::string now = field(s, "state") + field(s, "link") + field(s, "problem") + field(s, "bind") + field(s, "bind_step") + field(s, "cmd_state"); if (!quiet || now != was) std::fprintf(say, "%s\n", s.c_str()); was = now;
      if (!bound && field(s, "bind") == "found") { bound = true; std::fprintf(say, "BOUND %s\n", field(s, "found").c_str()); }
      if (t.listen && !field(s, "heard_vtx").empty()) { std::fprintf(say, "IDS %s %s\n", field(s, "heard_goggles").c_str(), field(s, "heard_vtx").c_str()); break; }
      const std::string st = field(s, "state"); if (st == "error" || st == "stopped") { code = field(s, "bind") == "partial" ? 0 : 1; break; }
      if (!cmd.empty() && field(s, "link") == "true" && s.find("\"tel\":{\"") != std::string::npos && e.command(cmd)) cmd.clear();
    }
    e.stop(); s = e.status(); std::fprintf(say, "%s\n", s.c_str()); if (const char *f = std::getenv("COUNT")) { long k = 0; { std::ifstream i(f); i >> k; } std::ofstream(f) << k + std::atol(field(s, "sent").c_str()); } }
  if (o.mkv.active()) std::fprintf(stderr, "recorded %d pictures\n", int(o.mkv.pictures())); o.mkv.close(); { std::lock_guard l(o.m); o.end = true; } g_stop = true; o.c.notify_all(); o.t.join(); std::fprintf(say, "pictures %d, not written for a slow player %d\n", int(n), o.lost); return code;
}
