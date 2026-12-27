// SPDX-License-Identifier: GPL-2.0-only
// The receiver for the RTL8812BU (TP-Link Archer T4U v3), a library of its own: the RTL8812EU's engine stays as it is. Plain C, as both have their own C++ library inside.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define T4U_API __attribute__((visibility("default")))
struct t4u_out { void (*picture)(const uint8_t *, size_t, int key, int config); void (*log)(const char *); };   // from the library's threads
// fd: the adapter as Android opened it (< 0: search the bus). listen: sends nothing, reads the IDs of goggles and VTX that are linked. False: it runs already.
T4U_API int t4u_start(int fd, int channel_mhz, uint32_t goggles, uint32_t vtx, int listen, struct t4u_out out);
T4U_API void t4u_stop(void);
T4U_API int t4u_active(void);                              // the last start was this library's (running or ended)
T4U_API void t4u_power(int quarter_db);                    // above the lowest level (index 12), in force from the next start; never more than the adapter's calibrated level
T4U_API void t4u_quality(int more);                        // 16QAM instead of QPSK
T4U_API size_t t4u_status(char *buf, size_t n);            // the JSON of Engine::status()
T4U_API size_t t4u_log(char *buf, size_t n);               // the last lines, without IDs
T4U_API void t4u_note(const char *);                       // a line of the app's for that log
T4U_API size_t t4u_weak(uint8_t *buf, size_t n);          // captured blocks of weak signal, of this run or the last; returns their size, copies when n is enough
T4U_API size_t t4u_osd(int known, uint16_t *buf, size_t n);  // Osd::screen(), 0: unchanged
#ifdef __cplusplus
}
#endif
