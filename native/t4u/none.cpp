// SPDX-License-Identifier: GPL-2.0-only
// In place of libt4u.so when it was not built (see build.sh): no RTL8812BU, everything else works.
// So that the app needs no second way through its code: the same functions, which only say that the support is missing.
#include <cstring>
#include "t4u.h"
int t4u_start(int, int, uint32_t, uint32_t, int, struct t4u_out) { return 0; }
void t4u_stop(void) {}
int t4u_active(void) { return 0; }
void t4u_power(int) {}
void t4u_quality(int) {}
size_t t4u_status(char *b, size_t n) { static const char s[] = "{\"state\":\"error\",\"error\":\"this build has no support for the RTL8812BU, see native/t4u\"}"; if (sizeof s > n) return 0; std::memcpy(b, s, sizeof s); return sizeof s - 1; }
size_t t4u_log(char *, size_t) { return 0; }
void t4u_note(const char *) {}
size_t t4u_weak(uint8_t *, size_t) { return 0; }
size_t t4u_osd(int, uint16_t *, size_t) { return 0; }
