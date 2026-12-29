// Sixteen signed bytes: the few operations the error correction needs, on NEON (phones) and SSE4.1 (PC, emulator).
// Only what both instruction sets have, and saturating: a soft bit that overflows must stay at its limit, or the strongest value would turn into the
// opposite.
#pragma once
#include <cstdint>
#if defined(__aarch64__)
#include <arm_neon.h>
namespace avrx {
using b16 = int8x16_t;
inline b16 v_set(int8_t x) { return vdupq_n_s8(x); }
inline b16 v_add(b16 a, b16 b) { return vqaddq_s8(a, b); }
inline b16 v_sub(b16 a, b16 b) { return vqsubq_s8(a, b); }
inline b16 v_abs(b16 a) { return vqabsq_s8(a); }
inline b16 v_min(b16 a, b16 b) { return vminq_s8(a, b); }
inline b16 v_max(b16 a, b16 b) { return vmaxq_s8(a, b); }
inline b16 v_xor(b16 a, b16 b) { return veorq_s8(a, b); }
inline b16 v_or(b16 a, b16 b) { return vorrq_s8(a, b); }
inline b16 v_eq(b16 a, b16 b) { return vreinterpretq_s8_u8(vceqq_s8(a, b)); }
inline b16 v_sel(b16 m, b16 a, b16 b) { return vbslq_s8(vreinterpretq_u8_s8(m), a, b); }        // m ? a : b
inline b16 v_neg_if(b16 s, b16 a) { const b16 m = vshrq_n_s8(s, 7); return vsubq_s8(veorq_s8(a, m), m); }   // s < 0 ? -a : a
inline b16 v_78(b16 a) { return vsubq_s8(a, vshrq_n_s8(a, 3)); }                                // 7/8 of a value >= 0
inline b16 v_signs(b16 a) { return vshrq_n_s8(a, 7); }
inline bool v_all(b16 a) { return vminvq_u8(vreinterpretq_u8_s8(a)) != 0; }
inline bool v_any(b16 a) { return vmaxvq_u8(vreinterpretq_u8_s8(a)) != 0; }
inline void v_store(int8_t *p, b16 a) { vst1q_s8(p, a); }
inline b16 v_load(const int8_t *p) { return vld1q_s8(p); }
}
#else
#include <smmintrin.h>
namespace avrx {
using b16 = __m128i;
inline b16 v_set(int8_t x) { return _mm_set1_epi8(x); }
inline b16 v_add(b16 a, b16 b) { return _mm_adds_epi8(a, b); }
inline b16 v_sub(b16 a, b16 b) { return _mm_subs_epi8(a, b); }
// -128 has no positive counterpart in 8 bits, so it becomes -127 first (vqabs does the same on ARM)
inline b16 v_abs(b16 a) { return _mm_abs_epi8(_mm_max_epi8(a, _mm_set1_epi8(-127))); }
inline b16 v_min(b16 a, b16 b) { return _mm_min_epi8(a, b); }
inline b16 v_max(b16 a, b16 b) { return _mm_max_epi8(a, b); }
inline b16 v_xor(b16 a, b16 b) { return _mm_xor_si128(a, b); }
inline b16 v_or(b16 a, b16 b) { return _mm_or_si128(a, b); }
inline b16 v_eq(b16 a, b16 b) { return _mm_cmpeq_epi8(a, b); }
inline b16 v_sel(b16 m, b16 a, b16 b) { return _mm_blendv_epi8(b, a, m); }
inline b16 v_signs(b16 a) { return _mm_cmpgt_epi8(_mm_setzero_si128(), a); }
inline b16 v_neg_if(b16 s, b16 a) { const b16 m = v_signs(s); return _mm_sub_epi8(_mm_xor_si128(a, m), m); }
// SSE has no shift for single bytes: shift 16 bits and mask off what came over from the neighbour
inline b16 v_78(b16 a) { return _mm_sub_epi8(a, _mm_and_si128(_mm_srli_epi16(a, 3), _mm_set1_epi8(0x1f))); }
inline bool v_all(b16 a) { return _mm_movemask_epi8(_mm_cmpeq_epi8(a, _mm_setzero_si128())) == 0; }
inline bool v_any(b16 a) { return _mm_movemask_epi8(_mm_cmpeq_epi8(a, _mm_setzero_si128())) != 0xffff; }
inline void v_store(int8_t *p, b16 a) { _mm_storeu_si128(reinterpret_cast<__m128i *>(p), a); }
inline b16 v_load(const int8_t *p) { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p)); }
}
#endif
