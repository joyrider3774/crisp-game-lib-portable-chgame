// CHGame port: maths routines in place of newlib's.
//
// sqrtf() and fmodf(): newlib's are wrappers that handle the error cases
// (errno, SVID matherr) in double precision, which pulls in the soft-float
// double routines (about 2 KB of flash). These call the float cores directly;
// the results are the same, without the errno side effect.
//
// floorf() and ceilf(): the same results as newlib's (integer operations on
// the float's bits), but run from SRAM: the library, the platform layer and
// the games call them thousands of times a frame, and flash has 3 wait
// states on this chip.
#include <stdint.h>

// This build's settings (CGLP_FLASH_CODE, CGLP_FLASH_DRAW ...).
#include "buildConfig.h"

// (with the soft float, the "core" group: only CGLP_FLASH_CODE moves them
// to flash)
#if defined(__riscv) && !defined(CGLP_FLASH_CODE) && !defined(CGLP_FLASH_FLOOR)
#define CGLP_MATH_RAMFUNC(name) \
  __attribute__((section(".gnu.linkonce.r.app." #name), noinline, aligned(4)))
#else
#define CGLP_MATH_RAMFUNC(name)
#endif

typedef union {
  float f;
  uint32_t u;
} FloatBits;

// On the PC (tools/shot) only cglpFloorInt() is built: the rest replaces
// newlib's own routines on the chip.
#if defined(__riscv) || defined(CGLP_MATH_ALL)
float __ieee754_sqrtf(float x);
float __ieee754_fmodf(float x, float y);

float sqrtf(float x) { return __ieee754_sqrtf(x); }
float fmodf(float x, float y) { return __ieee754_fmodf(x, y); }


CGLP_MATH_RAMFUNC(floorf)
float floorf(float x) {
  FloatBits v = {x};
  uint32_t e = (v.u >> 23) & 0xFF;
  if (e >= 127 + 23) return x;  // already whole, or inf / NaN
  if (e < 127) {                // |x| < 1
    if ((v.u & 0x7FFFFFFFu) == 0) return x;  // +0 / -0
    return (v.u >> 31) ? -1.0f : 0.0f;
  }
  uint32_t mask = 0x007FFFFFu >> (e - 127);
  if ((v.u & mask) == 0) return x;  // whole
  if (v.u >> 31) v.u += mask;       // negative: away from zero
  v.u &= ~mask;
  return v.f;
}

float ceilf(float x) {
  FloatBits v = {x};
  uint32_t e = (v.u >> 23) & 0xFF;
  if (e >= 127 + 23) return x;
  if (e < 127) {
    if ((v.u & 0x7FFFFFFFu) == 0) return x;
    return (v.u >> 31) ? -0.0f : 1.0f;
  }
  uint32_t mask = 0x007FFFFFu >> (e - 127);
  if ((v.u & mask) == 0) return x;
  if (!(v.u >> 31)) v.u += mask;  // positive: away from zero
  v.u &= ~mask;
  return v.f;
}

#endif  // __riscv

// floor(x) as an int, straight from the float's bits: the same as
// (int)floorf(x) for |x| < 2^31 (beyond that, saturated). The library and the
// platform layer use it to turn coordinates into pixels without any
// soft-float call.
CGLP_MATH_RAMFUNC(cglpFloorInt)
int cglpFloorInt(float x) {
  FloatBits v = {x};
  int neg = (int)(v.u >> 31);
  int e = (int)((v.u >> 23) & 0xFF) - 127;
  if (e < 0) return (neg && (v.u & 0x7FFFFFFFu)) ? -1 : 0;
  if (e >= 31) return neg ? (int)0x80000000u : 0x7FFFFFFF;
  uint32_t m = (v.u & 0x007FFFFFu) | 0x00800000u;
  uint32_t r;
  int frac = 0;
  if (e >= 23) {
    r = m << (e - 23);
  } else {
    r = m >> (23 - e);
    frac = (m & ((1u << (23 - e)) - 1)) != 0;
  }
  if (!neg) return (int)r;
  return -(int)r - frac;
}

#if defined(__riscv) || defined(CGLP_MATH_ALL)
// sinf() and cosf(): the argument reduced to [-pi/4, pi/4] in 64-bit fixed
// point (pi/2 to 62 bits) and fdlibm's polynomials evaluated in 32-bit fixed
// point: integer multiplies instead of the dozens of soft-float operations
// newlib's take. Within 0.52 ulp of the true value for |x| < 8192
// (tools/floattest/sintest.c checks); a larger argument is first reduced
// with fmodf(x, 2 pi), which is coarser but leaves libm's reduction (and its
// own floorf) out.

static inline __attribute__((always_inline)) int32_t mulq31(int32_t a, int32_t b) {
  return (int32_t)(((int64_t)a * b + (1 << 30)) >> 31);  // rounded
}

static inline __attribute__((always_inline)) int clz64(uint64_t v) {
  int n = 0;
  if (!(v >> 32)) { n += 32; v <<= 32; }
  if (!(v >> 48)) { n += 16; v <<= 16; }
  if (!(v >> 56)) { n += 8; v <<= 8; }
  if (!(v >> 60)) { n += 4; v <<= 4; }
  if (!(v >> 62)) { n += 2; v <<= 2; }
  if (!(v >> 63)) { n += 1; }
  return n;
}

// 64-bit shifts by a variable count (0..63) in 32-bit halves: the compiler
// would call libgcc's __ashldi3 / __lshrdi3 / __ashrdi3, in flash.
static inline __attribute__((always_inline)) uint64_t shl64(uint64_t v, int n) {
  uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32);
  if (n >= 32) return (uint64_t)(lo << (n - 32)) << 32;
  if (n == 0) return v;
  return ((uint64_t)((hi << n) | (lo >> (32 - n))) << 32) | (uint32_t)(lo << n);
}
static inline __attribute__((always_inline)) uint64_t shr64(uint64_t v, int n) {
  uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32);
  if (n >= 32) return hi >> (n - 32);
  if (n == 0) return v;
  return ((uint64_t)(hi >> n) << 32) | ((lo >> n) | (hi << (32 - n)));
}
static inline __attribute__((always_inline)) int64_t sar64(int64_t v, int n) {
  uint32_t lo = (uint32_t)v;
  int32_t hi = (int32_t)((uint64_t)v >> 32);
  if (n >= 32) return (int64_t)(hi >> (n - 32));
  if (n == 0) return v;
  return (int64_t)(((uint64_t)(uint32_t)(hi >> n) << 32) | ((lo >> n) | ((uint32_t)hi << (32 - n))));
}

// A fixed-point value (frac fraction bits) as a float, rounded to nearest even.
static float fixedToFloat(int64_t v, int frac) {
  FloatBits r;
  if (!v) { r.u = 0; return r.f; }
  uint32_t sign = 0;
  uint64_t a = (uint64_t)v;
  if (v < 0) { sign = 0x80000000u; a = 0 - a; }
  int lz = clz64(a);
  a = shl64(a, lz);  // leading 1 at bit 63
  int e = 63 - lz - frac + 127;
  uint32_t m = (uint32_t)(a >> 40);  // 24 bits
  uint64_t rest = a & 0xFFFFFFFFFFull;
  uint64_t half = 0x8000000000ull;
  if (rest > half || (rest == half && (m & 1))) {
    m++;
    if (m == 0x01000000u) { m >>= 1; e++; }
  }
  r.u = sign | ((uint32_t)e << 23) | (m & 0x007FFFFFu);  // |result| <= 1: normal
  return r.f;
}

#define PIO2_Q62 0x6487ED5110B4611Aull  // pi/2 * 2^62

static float cglpSinCos(float x, int wantCos) {
  FloatBits v = {x};
  int e = (int)((v.u >> 23) & 0xFF) - 127;
  if (e == 128) { v.u = 0x7FC00000u; return v.f; }  // inf, NaN: NaN
  if (e < -12) return wantCos ? 1.0f : x;             // |x| < 2^-12
  if (e >= 13) {  // |x| >= 8192
    x = fmodf(x, 6.28318530717958647692f);
    v.f = x;
    e = (int)((v.u >> 23) & 0xFF) - 127;
    if (e < -12) return wantCos ? 1.0f : x;
  }
  // x in fixed point with as many fraction bits as fit (F, at most 62):
  // exact, its last bit being 2^(e-23)
  int F = e >= 0 ? 61 - e : 62;
  uint64_t m = (v.u & 0x007FFFFFu) | 0x00800000u;
  int sh = e - 23 + F;
  int64_t X = (int64_t)(sh >= 0 ? shl64(m, sh) : shr64(m, -sh));
  if (v.u >> 31) X = -X;
  // k = the nearest whole number of quarter turns, r = x - k * pi/2
  int k = cglpFloorInt(x * 0.636619772f + 0.5f);
  uint32_t uk = (uint32_t)(k < 0 ? -k : k);
  int drop = 62 - F;
  uint64_t p = shr64(PIO2_Q62, drop);  // pi/2 with F fraction bits
  uint64_t kp = (uint64_t)uk * (uint32_t)p + ((uint64_t)(uk * (uint32_t)(p >> 32)) << 32);
  if (drop) kp += shr64((uint64_t)uk * (uint32_t)(PIO2_Q62 & (shl64(1, drop) - 1)), drop);
  int64_t rF = k < 0 ? X + (int64_t)kp : X - (int64_t)kp;
  int32_t r = (int32_t)sar64(rF, F - 31);  // Q.31
  int32_t z = mulq31(r, r);
  int q = (k + wantCos) & 3;  // cos(x) = sin(x + pi/2)
  if (q & 1) {
    // cos r = 1 - z/2 + z^2 (C1 + z (C2 + ...))
    int32_t c = mulq31(z, 4);
    c = mulq31(z, c - 592);
    c = mulq31(z, c + 53261);
    c = mulq31(z, c - 2982616);
    c = c + 89478485;
    int64_t cq = ((int64_t)1 << 31) - ((z + 1) >> 1) + mulq31(z, mulq31(z, c));
    return fixedToFloat(q == 1 ? cq : -cq, 31);
  }
  // sin r = r + r z (S1 + z (S2 + ...))
  int32_t s = mulq31(z, -54);
  s = mulq31(z, s + 5918);
  s = mulq31(z, s - 426088);
  s = mulq31(z, s + 17895697);
  s = s - 357913941;
  int32_t f = mulq31(z, s);  // the relative correction, r^2 * (S1 + ...)
  // r * f at r's own precision (64 x 32 bits): rF * f / 2^31, rounded
  int32_t hi = (int32_t)(rF >> 32);
  uint32_t lo = (uint32_t)rF;
  int64_t delta = ((int64_t)hi * f) * 2 + (((int64_t)lo * f + (1 << 30)) >> 31);
  int64_t sq = rF + delta;
  return fixedToFloat(q == 0 ? sq : -sq, F);
}

float sinf(float x) { return cglpSinCos(x, 0); }
float cosf(float x) { return cglpSinCos(x, 1); }
#endif  // __riscv
