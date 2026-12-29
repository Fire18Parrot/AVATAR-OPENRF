// bind_check: the binding steps (avatar/bindflow.h) against a scripted VTX that follows the firmware report. No radio, sends nothing.
#include "../avatar/bindflow.h"
#include <cstdio>
#include <functional>
#include <vector>
using namespace avrx; using F = BindFlow;
// Made-up IDs.
static constexpr uint32_t G = 0x1900c3d4, X = 0x19001234, Y = 0x1900a1b2;
// VTX: bind mode (phase 1 any goggles, 2 heard our c, 3 waits for the pair flag to go away) or normal (knows G). saved: what it wrote.
// Times in ms. Those of the VTX come from its program [C]: 2000 without a beacon it lets go, 300 is a short restart of its radio.
struct Vtx {
  uint32_t id; bool binding; int64_t scan = 300; bool deaf_after_c = false, on = true; uint32_t ap = F::kAny, saved = 0; int phase = 1, state = 1; int64_t quiet = 0, heard = -9999, up = 0; int k = 0;
  // a beacon arrives; answers with 1 = reply, 2 = video, 0 = nothing
  int beacon(int64_t t, const F::Want &w) {
    if (!on || t < quiet) return 0; if (t - heard > 2000 && state > 1) state = 1;
    const bool mine = w.vtx == id, any = w.vtx == F::kAny, pairing = binding && phase == 1;
    if (state == 1) { if (w.connected || !(any || mine) || (pairing && !w.pair)) return 0; heard = t; state = 2; return 1; }
    if (!w.connected) { heard = t; state = 2; return 1; } if (!mine) return 0; heard = t; if (state == 2) { state = 3; up = t; }
    // 50 and 1500 [G]: long enough for the steps to be seen apart; the real VTX has other checks here.
    if (pairing && w.pair && t - up > 50) { ap = G; phase = 3; state = 1; quiet = t + (deaf_after_c ? 1 << 30 : scan); return 0; }
    if (binding && phase == 3 && !w.pair && t - up > 1500) saved = ap;
    return ++k % 8 == 0 ? 1 : 2;
  }
  uint32_t names() const { return binding && phase == 1 ? F::kAny : G; }
};
static int bad = 0;
static void ok(bool c, const char *w) { std::printf("  %s %s\n", c ? "ok  " : "FAIL", w); bad += !c; }
// lose(t, step): this reply is not received. at(t, flow): interference with the run.
static F run(std::vector<Vtx> &v, char until = 'e', std::function<bool(int64_t, F::Step)> lose = {}, std::function<void(int64_t, F &)> at = {}) {
  F f; f.start(0, G, until); std::string path; char was = 0; int64_t t = 0;
  // 7 ms: about one beacon in each frame of 7.163 ms.
  for (; f.running() && t < 200000; t += 7) { f.tick(t); if (at) at(t, f); if (!f.running()) break; if (f.letter() != was) path += was = f.letter();
    const F::Want w = f.want(); for (auto &x : v) { const uint32_t nm = x.names(); const int a = x.beacon(t, w); if (!a || (lose && lose(t, f.step))) continue; f.signal(t); if (a == 1) f.reply(t, nm, x.id); else f.video(t); } }
  std::printf("  path %s, end %s, note '%s', ID %08x, %.1f s\n", path.c_str(), f.step == F::Done ? "done" : f.step == F::Partial ? "partial" : f.step == F::Failed ? "failed" : "RUNNING", f.note.c_str(), f.id, double(t) / 1e3); return f;
}
int main() {
  { std::puts("normal"); std::vector<Vtx> v{{X, true}}; auto f = run(v); ok(f.step == F::Done && f.id == X && v[0].saved == G, "bound and saved"); ok(f.want() == F::Want{true, false, X}, "goes on with connected beacons"); }
  { std::puts("four of five replies lost"); int k = 0; std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', [&](int64_t, F::Step) { return ++k % 5 != 0; }); ok(f.step == F::Done && v[0].saved == G, "bound"); }
  { std::puts("all replies of the first 3 s of step d lost"); int64_t d0 = -1; std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', [&](int64_t t, F::Step s) { if (s == F::D && d0 < 0) d0 = t; return s == F::D && t - d0 < 3000; }); ok(f.step == F::Done && v[0].saved == G, "bound"); }
  { std::puts("wrong ID and foreign goggles in between"); std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', {}, [&](int64_t t, F &q) { if (t % 700 == 0) q.reply(t, 0x19aaaaaa, 0x19bbbbbb); if (q.step >= F::C && t % 70 == 0) q.reply(t, G, Y); if (t == 14) q.reply(t, G, 0x19cccccc); }); ok(f.step == F::Done && f.id == X && v[0].saved == G, "the right one bound"); }
  { std::puts("only a wrong ID during step e"); std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', {}, [&](int64_t t, F &q) { if (q.step == F::E) { v[0].on = false; if (t % 70 == 0) q.reply(t, G, Y); } }); ok(f.step == F::Failed && f.note != "", "not reported as bound"); }
  { std::puts("two VTXs in bind mode"); std::vector<Vtx> v{{X, true}, {Y, true}}; auto f = run(v); ok(f.step == F::Failed && f.note == "two_vtx" && !v[0].saved && !v[1].saved, "refused"); }
  { std::puts("a known VTX is on, too"); std::vector<Vtx> v{{X, true}, {Y, false}}; auto f = run(v); ok(f.step == F::Done && f.id == X && v[0].saved == G, "the one in bind mode is bound"); }
  { std::puts("only a known VTX, not in bind mode"); std::vector<Vtx> v{{Y, false}}; auto f = run(v); ok(f.step == F::Done && f.id == Y && f.note == "no_restart", "works, with a note"); }
  { std::puts("silent for good after step c"); std::vector<Vtx> v{{X, true, 300, true}}; auto f = run(v); ok(f.step == F::Failed && f.note == "lost", "failed"); }
  { std::puts("comes back 8 s after step c"); std::vector<Vtx> v{{X, true, 8000}}; auto f = run(v); ok(f.step == F::Done && v[0].saved == G, "bound"); }
  { std::puts("nobody there"); std::vector<Vtx> v; auto f = run(v); ok(f.step == F::Failed && f.note == "no_reply", "failed after 60 s"); }
  { std::puts("switched off 2 s into step e"); int64_t e0 = -1; std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', {}, [&](int64_t t, F &q) { if (q.step == F::E && e0 < 0) e0 = t; if (e0 >= 0 && t - e0 > 2000) v[0].on = false; }); ok(f.step == F::Failed, "not reported as bound"); }
  { std::puts("odd ID"); std::vector<Vtx> v{{0x42001234, true}}; auto f = run(v); ok(f.step == F::Done && f.note == "odd_id", "bound with a warning"); }
  for (char s : {'a', 'b', 'c', 'd', 'e'}) { std::printf("cancel in step %c\n", s); std::vector<Vtx> v{{X, true}}; auto f = run(v, 'e', [&](int64_t, F::Step q) { return s == 'a' && q == F::A; }, [&](int64_t t, F &q) { if (q.letter() == s && t - q.ts >= 7) q.cancel(); }); ok(f.step == F::Failed && f.note == "cancelled" && f.letter() == s, "cancelled"); }
  { std::puts("step a only"); std::vector<Vtx> v{{X, true}}; auto f = run(v, 'a'); ok(f.step == F::Partial && f.letter() == 'a' && f.seen[X].n > 1000 && v[0].phase == 1, "stays in a, counts replies, VTX unchanged"); }
  { std::puts("steps a and b"); std::vector<Vtx> v{{X, true}}; auto f = run(v, 'b'); ok(f.step == F::Partial && f.id == 0 + X && v[0].phase == 1, "ID read, VTX unchanged"); }
  std::printf("%s\n", bad ? "FAILED" : "all good"); return bad != 0;
}
