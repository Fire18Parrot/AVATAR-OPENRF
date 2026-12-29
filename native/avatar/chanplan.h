// The channels: where the adapter is tuned for each, and what must hold for it. A row that breaks a rule does not compile; engine.cpp asks tuning_allowed() again right before tuning.
// WiFi centre in 5 MHz steps, HT40. Beacon centre = channel + 2.5 MHz. The 20 MS/s captures fold, so any 18.9 MHz of video fits; what counts is where it lies in the analogue filter:
// video at +9 or +10 loses its last carriers at the filter's upper edge (measured at +9: 4 to 7 dB down at 18.3 MHz), but keeps the beacon clear of the WiFi pilots at +7.8 and +16.6 MHz.
// [M] measured on one RTL8812EU, [G] a guess. The rules come from how the beacon is made (a Wi-Fi packet whose waveform contains it), the radar limit
// from the law in Europe (weather radar, 5600 to 5650 MHz).
#pragma once
#include <cstdint>
#include <vector>
namespace avrx {
struct ChanPlan { int channel_mhz, wifi_centre_mhz; double beacon_off_hz, video_off_hz; bool extra; };   // offsets from the WiFi centre; extra: not in the goggles' own list
inline constexpr int kRadarHi = 5650, kTopCentre = 5885;                                                  // end of the weather radar band: no packet touches it; highest centre the adapter's driver has values for
// Wi-Fi channel number = (MHz - 5000) / 5; HT40 is named after its lower half, 10 MHz below the centre
constexpr int wifi_primary(int centre) { return (centre - 5000) / 5 - 2; }                               // HT40 with the second half above, as proven on 5830 (164)
constexpr int wifi_centre(int primary) { return 5000 + 5 * (primary + 2); }
// c - 20: lower edge of the 40 MHz packet
constexpr bool tuning_allowed(int c) { return c % 5 == 0 && c - 20 > kRadarHi && c <= kTopCentre && wifi_centre(wifi_primary(c)) == c; }   // everything offered lies above the radar band
// 312.5 kHz: distance of Wi-Fi carriers. 11, 25 and 53 are the pilots of HT40 (IEEE 802.11). 2.5 MHz: half the beacon and a little more
constexpr bool clear_of_pilots(double ab) { for (int k : {0, 11, 25, 53}) { const double d = ab - k * 312.5e3; if ((d < 0 ? -d : d) < 2.5e6) return false; } return true; }   // WiFi pilots and the hole at the centre are not ours to fill
constexpr bool plan_ok(const ChanPlan &p) {
  const double b = p.beacon_off_hz, v = p.video_off_hz, ab = b < 0 ? -b : b, av = v < 0 ? -v : v;
  return tuning_allowed(p.wifi_centre_mhz) && b == (p.channel_mhz - p.wifi_centre_mhz) * 1e6 + 2.5e6 && v == (p.channel_mhz - p.wifi_centre_mhz) * 1e6
    // 58: last carrier of an HT40 packet that is used
    && ab + 2.4e6 <= 58 * 312.5e3                                                                        // the beacon (4.7 MHz) inside the packet's carriers,
    && clear_of_pilots(ab)                                                                               // and clean
    // 9.46 MHz: half of 1728 carriers of 10.9375 kHz. 19.5 instead of 20 [G]: the filter's edge is not sharp
    && av + 9.46e6 <= 19.5e6;                                                                            // the video inside the 40 MHz filter
}
constexpr ChanPlan plan(int ch, int centre, bool extra) { return {ch, centre, (ch - centre) * 1e6 + 2.5e6, (ch - centre) * 1e6, extra}; }
inline constexpr ChanPlan kChannels[] = {
  plan(5735, 5725, false), plan(5770, 5760, false), plan(5805, 5795, false), plan(5839, 5830, false),     // the goggles' list; 5839 is the proven one
  plan(5695, 5685, true), plan(5700, 5690, true), plan(5745, 5735, true), plan(5878, 5870, true),
  // 5914 is missing: its centre (5905, channel 181) lies above the range the adapter's driver has values for (up to 177 = 5885)
  // 5660 is missing: with centre 5670 the packet ends exactly at the radar band, and a WiFi pilot sits in the beacon (4 % wrong bits before any noise), and from 5675 up the video leaves the filter
};
constexpr bool all_ok() { for (const ChanPlan &p : kChannels) if (!plan_ok(p)) return false; return true; }
static_assert(all_ok(), "a channel breaks a rule");
// These two lines are the test: channels that were tried and are bad must stay forbidden
static_assert(!plan_ok(plan(5660, 5670, true)) && !plan_ok(plan(5660, 5675, true)) && !plan_ok(plan(5660, 5665, true)) && !plan_ok(plan(5914, 5905, true)));
static_assert(!tuning_allowed(5665) && !tuning_allowed(5670) && !tuning_allowed(5625) && !tuning_allowed(5580) && !tuning_allowed(5910) && !tuning_allowed(5829));
inline const std::vector<ChanPlan> &channels() { static const std::vector<ChanPlan> v(std::begin(kChannels), std::end(kChannels)); return v; }
inline const ChanPlan *find_channel(int mhz) { for (const ChanPlan &p : kChannels) if (p.channel_mhz == mhz) return &p; return nullptr; }
} // namespace avrx
