// SPDX-License-Identifier: GPL-2.0-only
// decoder.h compiled by itself (vdec.cpp, -ffast-math: three times faster as WebAssembly).
#pragma once
#include <cstddef>
#include <memory>
#include "decoder.h"
struct VDec { VDec(const uint8_t *tables, size_t n); ~VDec(); avrx::ShotResult shot(const uint64_t *w, int n, int lock_shift = 999); void set_fast(bool on, bool hurry); /* hurry: no second try */ void set_hole(int from, int to); /* for the shots from now on; 0, 0: none */ int mix20 = 0; struct I; std::unique_ptr<I> i; };
