// SPDX-License-Identifier: GPL-2.0-only
// Avatar VTX receiver as a library (from avrx/avlive.cpp): one RTL8812EU sends the goggles' beacons, at its lowest power unless told otherwise, and
// receives the VTX's video, telemetry and command answers. Or a recording is played back (no adapter, nothing sent).
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "chanplan.h"
namespace avrx {
struct EngineConfig { std::string tables, beacons, commands; int threads = 4; };   // paths of the asset files; commands is no longer read (the engine makes the command packets itself)
struct EngineOut {
  std::function<void(const uint8_t *, size_t, bool key, bool config)> picture;     // one whole picture (or the parameter sets), Annex B
  std::function<void(const std::string &)> log;
};
// What to receive. The default is the proven one. bind: vtx is ignored; the steps of bindflow.h run (60 s for an answer, 115 s for the steps after it), then the link of the new VTX follows.
// bind_until: tests only, stop sending after step a..d.
struct RadioTarget { int channel_mhz = 5839; uint32_t vtx = 0x1900a1b2; bool bind = false; char bind_until = 'e'; int own_search = -1; uint32_t goggles = 0x1900c3d4; bool second = false; bool listen = false, guard = true; };   // second: use another adapter, too, which only listens (PC)
//   // goggles: the ID we call ourselves; a VTX answers only the one it was bound with   // own_search: VTX ID in the searching beacons: 1 its own, 0 ffffffff, -1 as proven for the default (0), its own for others
// listen: sends nothing, reads the IDs of goggles that are on and of the VTX linked with them ("heard_goggles", "heard_vtx" in status). guard: listen for 2.5 s before sending, and do not start while goggles with our ID are on the channel
class Engine {
public:
  Engine(EngineConfig, EngineOut); ~Engine();
  bool start_radio(int usb_fd, RadioTarget = {});              // Android's fd of the adapter; < 0: search the bus (PC). Returns at once; false: see "error".
  bool start_replay(const std::string &path, bool loop, RadioTarget = {});   // 16,384-word captures, as avlive -w writes them
  void stop();                                                 // blocking
  void power(int index);                                       // our sending power, 0 (lowest, the default) to "power_max" in status (the adapter's own calibrated level), 0.25 dB a step. Kept until changed, also over a restart
  void ask(int every, int low, int base = 4);                           // the same with a chosen pattern: of 'every' beacons the first asks one rate step up, the second for step 'low' (3, 2; 0: none)
  void quality(bool more);                                     // ask the VTX for more video: about 3.6 instead of 1.3 Mbit/s, for a little less range
  // A setting of the VTX: "4:10" = camera command 4 with 10, "res:1080:60" (720 or 1080, 60 or 100), "txp:10" (its power, N + 4 = dBm: 10, 19, 21, 23, 24), "standby:0". The VTX keeps them. False: not one of the allowed values (engine.cpp, request()), no link, or another is under way. The outcome is in status(): cmd, cmd_state.
  bool command(const std::string &name);
  std::vector<uint16_t> osd(int known);                        // the flight controller's OSD, see osd.h; empty if unchanged since version known (-1: always)
  std::string status();                                        // JSON. "bind": off, waiting, found (then "found":"<id>"), failed; with "bind_step" a..e, "bind_note" and "candidate". "problem": why there is no picture, "" if nothing is known to be wrong:
                                                               // With a second adapter "rx2": its chip, "rx2_state", "rx2_blocks", "rx2_level", "rx2_evm", and of all blocks "had_both", "had_first", "had_second" (only that one), "had_none".
                                                               // "pics_dropped": pictures thrown away because the taker was too slow.
                                                               // no_signal, no_sync, modulation, no_decode, bandwidth_40, bandwidth_10, no_video
private:
  struct Impl; std::unique_ptr<Impl> p;
};
} // namespace avrx
