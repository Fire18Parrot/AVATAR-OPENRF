// Makes the goggles' beacons as WiFi packets (HT40, MCS7, short guard, BCC, scrambler seed 71) whose waveform contains the beacon.
// Port of our Python {build_seq,build_bind,build_beacon,htpkt}.py and enc.py. Calculation only: sends nothing.
// Every function may be called from any thread, keeps no state between calls and never throws: an empty result means bad arguments or no memory.
// Labels used in these two files: [M] measured, [C] read from firmware code, [G] a guess.
#pragma once
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
namespace avrx {

// 264 Wi-Fi symbols of 540 bits: as few as cover the beacon's 0.94 ms, two before and one after it
inline constexpr size_t kBeaconBytes = 17813;   // one packet WITHOUT the 4 checksum bytes (the adapter adds them), as in beacons.bin and commands.bin
// [M] against one pair of goggles; how large an error the VTX tolerates is not known
inline constexpr double kBeaconFineHz = 1046;   // measured fine correction, always added to beacon_off_hz

struct BeaconPlan {
  int channel_mhz = 5839;          // goes into the message only (4900..5923)
  // Beacon centre from the WiFi centre, without the fixed fine correction. Allowed: +-15.5 MHz, but only 11.5..14 MHz to either side is clean:
  // elsewhere a WiFi pilot (carriers 11, 25, 53) or the hole at the centre spoils 1/8 or more of the beacon's carriers.
  double beacon_off_hz = 11.5e6;
  uint32_t goggles = 0x1900c3d4, vtx = 0x1900a1b2;
  bool pair = false;               // byte 4 bit 0: pairing with a VTX in bind mode (bind steps a and c)
  bool binding = false;            // searching beacons with bytes 13-16 = 00c00300 as in every recorded bind beacon, not 00c00600; pair = true implies it (needed for bind step d)
  bool search_known = false;       // searching beacons carry vtx instead of ffffffff
  // Fixed so far; meanings from research notes, s5_fw/REPORT.md.
  int optional_channel = 0xff;     // byte 9 bits 4-7, byte 10 bits 0-3; ff = none
  int bandwidth = 4;               // byte 10 bits 4-6: 4 = 20 MHz
  int mcs = 4;                     // rate step asked from the VTX in connected beacons (byte 7 bits 0-2)
};
std::vector<std::vector<uint8_t>> make_link_beacons(const BeaconPlan &, int threads);                    // 288: 150 searching, then connected; the last 32 repeat
std::vector<std::vector<uint8_t>> make_search_beacons(const BeaconPlan &, int n, int threads);           // searching or binding only, VTX ID ffffffff; n <= 4096
std::vector<uint8_t> make_command_beacon(const BeaconPlan &, int index, const std::vector<uint8_t> &element, int threads);   // connected beacon number index with an extra element of up to 11 bytes (first byte = length << 2)

// Channel change while linked: the connected beacons to send on the OLD channel (p: old channel, offset and IDs), with countdown n..1 (n <= 31) and numbers index, index + 1, ...
// After the last one go on with ordinary connected beacons of the new channel. Built from the firmware's code, not tested on air.
std::vector<std::vector<uint8_t>> make_change_beacons(const BeaconPlan &p, int new_channel_mhz, int index, int n, int threads);

// The two steps by themselves, for other sequences.
using BeaconMessage = std::array<uint8_t, 36>;
enum class BeaconKind { Search, SearchHeard, Handover, Connected };                                      // A, C, K, L of build_seq.py
// index: number in the sequence (frame counter, clock). arg: Handover = countdown n..1; Connected = beacons since the first connected one (level ramp).
BeaconMessage beacon_message(const BeaconPlan &, BeaconKind, int index, int arg = 0, const std::vector<uint8_t> &element = {});
BeaconMessage with_channel_change(BeaconMessage, int new_channel_mhz, int countdown);                    // byte 7 bits 3-7, bytes 8-9: both change flags and the new channel
std::vector<std::vector<uint8_t>> make_packets(const BeaconPlan &, const std::vector<BeaconMessage> &, int threads);
// For radios that can send I/Q: the beacon itself at 5.6 MS/s, centred on 0 (send it at channel + 2.5 MHz). 5247 samples, 0.94 ms.
std::vector<std::complex<float>> beacon_wave(const BeaconMessage &);
// Packets one at a time while sending. The constructor does the work common to one beacon_off_hz (a few ms); after that any number of threads may call
// packet() on the same object. IDs, channel and flags are in the message, so one object serves all steps of a bind on one channel.
// Slot i: maker.packet(beacon_message(plan, BeaconKind::Search, i)), or (plan, BeaconKind::Connected, i, i - first_connected). i may be any number >= 0.
class BeaconMaker {
 public:
  explicit BeaconMaker(double beacon_off_hz = 11.5e6) noexcept;
  bool ok() const noexcept { return bool(m_); }                                  // false: offset out of range or no memory
  void reseed(int seed);   // LOCAL: packets for another scrambler seed (1..127); not while another thread makes packets
  std::vector<uint8_t> packet(const BeaconMessage &) const noexcept;             // kBeaconBytes, or empty on failure
  struct Tables;
 private:
  std::shared_ptr<const Tables> m_;
};
#ifdef BEACONGEN_STATS
double beacongen_margin();   // smallest distance of a wanted point from a rounding boundary so far (the spacing of the points is 2)
#endif
}  // namespace avrx
