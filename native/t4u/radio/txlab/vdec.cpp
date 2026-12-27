// SPDX-License-Identifier: GPL-2.0-only
#include "vdec.h"
struct VDec::I { avrx::Tables t; avrx::Decoder d; I(const uint8_t *p, size_t n) : t(p, n), d(t) {} };
VDec::VDec(const uint8_t *p, size_t n) : i(std::make_unique<I>(p, n)) { i->d.bits_hint = 2; }
VDec::~VDec() = default;
void VDec::set_fast(bool on, bool hurry) { i->d.fast = on; i->d.hurry = hurry; }
void VDec::set_hole(int a, int b) { i->d.hole0 = a; i->d.hole1 = b; }
avrx::ShotResult VDec::shot(const uint64_t *w, int n, int lock) { i->d.mix20 = mix20; i->d.lock_shift = lock; return i->d.shot(w, n); }
