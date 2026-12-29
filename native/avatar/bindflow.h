// Binding a VTX in five steps (from its firmware: research notes, s5_fw/REPORT.md, part 2; works on air). No radio in here: replies and times (ms) go in, the kind of beacon to send comes out.
//   a  searching, pair flag, no VTX ID: wait for an answer           b  the same beacons: read the ID several times, look for a second VTX
//   c  connected, pair flag, that ID: the VTX takes our ID and restarts (goes silent)       d  searching, no pair flag, that ID: wait until it answers again
//   e  connected, no pair flag, that ID: after some seconds the VTX saves. Only then Done, and only if video came: a VTX that merely answers may not have stored anything.
#pragma once
// "[C]" below: read from the VTX's or the goggles' firmware, "[M]": seen on air, "[G]": a guess (chosen, worked, nothing else compared). Same labels as
// in docs/RESEARCH.md of AVATAR-SBC-VRX.
#include <cstdint>
#include <map>
#include <string>
namespace avrx {
struct BindFlow {
  enum Step { A, B, C, D, E, Done, Partial, Failed };
  struct Want { bool connected, pair; uint32_t vtx; bool operator==(const Want &) const = default; };
  // 60 s [G]: enough to walk over and press the button. 115 s: the VTX's bind mode ends after 120 s [C]
  static constexpr int64_t kFind = 60000, kAll = 115000;                       // for the first answer; for the steps after it (the VTX stays in bind mode for about 120 s)
  // kAgain: after its restart the VTX scans ten channels; 2 to 11 s until it found us (3 links on air)
  // kPick / kPickMax: listen 1 s for a second VTX, 4 s when the first is hard to read [G]. kQuiet: 0.7 s without a signal = it restarts [G]. kRestart:
  // if it did not go away by then, it never will [G]. kHold: 5 s of good link, because the VTX saves only some time after it is connected [C: it does
  // save, G: how long]. kGap, kLost, kNoId [G]; kLost must be more than the 2.0 s after which the VTX itself gives up [C]
  static constexpr int64_t kPick = 1000, kPickMax = 4000, kQuiet = 700, kRestart = 6000, kAgain = 25000, kHold = 5000, kGap = 1000, kLost = 2500, kNoId = 10000;
  static constexpr uint32_t kAny = 0xffffffffu;
  struct Seen { int n = 0; bool any = false; };                                // any: it named no goggles, as a VTX in bind mode does
  uint32_t me = 0, id = 0; Step step = Failed, last_step = A, until = E; std::string note; std::map<uint32_t, Seen> seen; int64_t t0 = 0, ts = 0, last = 0, hold = 0, sure = 0, ta = 0; int n = 0; bool again = false, pic = false;   // pic: video seen in this step

  void start(int64_t t, uint32_t goggles, char stop_after = 'e') { *this = BindFlow{}; me = goggles; until = stop_after >= 'a' && stop_after <= 'e' ? Step(stop_after - 'a') : E; t0 = t; go(A, t); }
  bool running() const { return step <= E; }
  char letter() const { return char('a' + int(step <= E ? step : last_step)); }  // the step it is in, or ended in
  Want want() const { return step == C ? Want{true, true, id} : step == E || step == Done ? Want{true, false, id} : step == D ? Want{false, false, id} : Want{false, true, kAny}; }
  void cancel() { if (running()) fail("cancelled"); }

  void reply(int64_t t, uint32_t goggles, uint32_t vtx) {
    // ffffffff instead of our ID: a VTX in bind mode names no goggles [C]. Later than step c that would be somebody else's
    if (!running() || !vtx || vtx == kAny || (goggles != me && !(goggles == kAny && step <= C))) return;   // somebody else's
    if (step <= B) { Seen &s = seen[vtx]; s.n++; s.any |= goggles == kAny; if (step == A && until != A) { if (!again && !ta) ta = t; go(B, t); } return; }
    if (vtx != id) return;
    // two answers, not one: the first can still come from before its restart
    if (step == C) last = t; else if (step == D) { if (++n >= 2) next(E, t); } else alive(t);
  }
  void signal(int64_t t) { if (step == E && t - last > kGap) hold = t; if (step == C || step == E) last = t; }   // a VTX is on the air, content unread; normal for seconds: its answer names it in some blocks only
  void video(int64_t t) { if (step == C) last = t; else if (step == E) { pic = true; alive(t); } }   // a decoded block: connected beacons name one VTX, so it is that one
  void tick(int64_t t) {
    if (!running()) return;
    if (step == A && until == A && !seen.empty() && t - t0 > kFind) { step = Partial; return; }   // a test of step a alone: heard somebody, that was all
    if (t - (step == A && !again ? t0 : ta) > (step == A && !again ? kFind : kAll)) return fail(step == A && !again ? "no_reply" : "lost");
    if (step == B && t - ts >= kPick) {
      // an ID counts from the second answer on, the choice needs three [G]: every answer passes a checksum, so this is only against old ones that come
      // late
      int c = 0, a = 0; uint32_t v = 0, w = 0; for (auto &[k, s] : seen) if (s.n >= 2) { c++; v = k; if (s.any) { a++; w = k; } }
      if (c > 1 && a != 1) return fail("two_vtx");
      if (c > 1) v = w;                                                        // one of them is in bind mode, the others already know us
      // 19 and 1d: the only first bytes the goggles accept in a VTX ID [C]
      if (v && seen[v].n >= 3) { id = v; if ((v >> 24) != 0x19 && (v >> 24) != 0x1d) note = "odd_id"; next(C, t); } else if (t - ts >= kPickMax) { seen.clear(); go(A, t); }
    } else if (step == C) { if (t - last >= kQuiet) next(D, t); else if (t - ts >= kRestart) { if (note.empty()) note = "no_restart"; next(D, t); } }   // it never went away: probably it was not in bind mode and knows us already
    else if (step == D) { if (t - ts >= kAgain) { again = true; seen.clear(); note.clear(); id = 0; go(A, t); } }   // it may have missed step c and still be in bind mode
    else if (step == E && (t - last >= kLost || t - sure >= kNoId)) go(D, t);
  }
private:
  void go(Step s, int64_t t) { step = s; if (s <= E) last_step = s; ts = last = hold = sure = t; n = 0; pic = false; }
  void next(Step s, int64_t t) { if (step >= until) { step = Partial; return; } go(s, t); }
  void alive(int64_t t) { if (n == 0 || t - last > kGap) hold = t; last = sure = t; if (++n >= 10 && pic && t - hold >= kHold) step = Done; }
  void fail(const char *why) { note = why; step = Failed; }
};
} // namespace avrx
