// CHGame port: single-precision soft float for the CH32X035 (RV32IMAC, no
// FPU), in place of libgcc's.
//
// libgcc's routines are generic (every rounding mode, exception flags) and
// run from flash, so a float add or multiply costs hundreds of cycles and the
// games spend a third of their time in them. These do only what C needs here,
// IEEE 754 binary32 with round-to-nearest-even, and give the same results:
// signed zeros, subnormals, infinities and NaN included (tools/floattest.c
// checks them against a PC's hardware). They are integer code, run from
// SRAM, and the linker takes them in place of libgcc's.
#include <stdint.h>

// This build's settings (CGLP_FLASH_CODE, CGLP_FLASH_DRAW ...).
#include "buildConfig.h"

// CGLP_LIBGCC_FLOAT: leave these out and use libgcc's (to compare).
#ifndef CGLP_LIBGCC_FLOAT

// The hot ones (multiply, add, compare, float to int) run from SRAM unless
// the game needs that RAM: CGLP_FLASH_FLOAT or CGLP_FLASH_CODE. The rest
// (CGLP_FLOAT_FLASH_FN) is called less and stays in flash.
#if defined(__riscv) && !defined(CGLP_FLASH_CODE)
#define CGLP_FLOAT_FN(name) \
  __attribute__((section(".gnu.linkonce.r.app." #name), used, noinline, aligned(4)))
#else
#define CGLP_FLOAT_FN(name) __attribute__((used, noinline))
#endif
#define CGLP_FLOAT_FLASH_FN(name) __attribute__((used, noinline))

typedef union {
  float f;
  uint32_t u;
} Bits;

#define SIGN 0x80000000u
#define QNAN 0x7FC00000u

static inline __attribute__((always_inline)) int clz32(uint32_t x) {
  int n = 0;
  if (!(x & 0xFFFF0000u)) { n += 16; x <<= 16; }
  if (!(x & 0xFF000000u)) { n += 8; x <<= 8; }
  if (!(x & 0xF0000000u)) { n += 4; x <<= 4; }
  if (!(x & 0xC0000000u)) { n += 2; x <<= 2; }
  if (!(x & 0x80000000u)) { n += 1; }
  return n;
}

// Rounds m (the significand with 3 guard bits, its leading 1 at bit 26 for a
// normal number) and packs it with exponent e (1 for a subnormal) and sign.
static inline __attribute__((always_inline)) uint32_t pack(uint32_t sign, int e,
                                                           uint32_t m) {
  uint32_t low = m & 7;
  m >>= 3;
  if (low > 4 || (low == 4 && (m & 1))) {
    m++;
    if (m == 0x01000000u) {  // rounded up to the next power of two
      m >>= 1;
      e++;
    }
  }
  if (e >= 255) return sign | 0x7F800000u;
  if (!(m & 0x00800000u)) return sign | m;  // subnormal (or zero)
  return sign | ((uint32_t)e << 23) | (m & 0x007FFFFFu);
}

CGLP_FLOAT_FN(addBits)
static uint32_t addBits(uint32_t a, uint32_t b) {
  uint32_t ea = (a >> 23) & 0xFF, eb = (b >> 23) & 0xFF;
  if (ea == 255 || eb == 255) {
    if ((ea == 255 && (a & 0x7FFFFF)) || (eb == 255 && (b & 0x7FFFFF))) return QNAN;
    if (ea == 255 && eb == 255 && ((a ^ b) & SIGN)) return QNAN;  // inf - inf
    return ea == 255 ? a : b;
  }
  // |a| >= |b|
  if ((a & 0x7FFFFFFFu) < (b & 0x7FFFFFFFu)) {
    uint32_t t = a; a = b; b = t;
    t = ea; ea = eb; eb = t;
  }
  uint32_t sign = a & SIGN;
  uint32_t ma = a & 0x7FFFFF, mb = b & 0x7FFFFF;
  if (ea) ma |= 0x800000; else ea = 1;
  if (eb) mb |= 0x800000; else eb = 1;
  if (!(a & 0x7FFFFFFFu)) {  // both zero
    return (a & b & SIGN);
  }
  ma <<= 3;
  mb <<= 3;
  uint32_t d = ea - eb;
  if (d) {
    if (d >= 27) mb = mb != 0;
    else mb = (mb >> d) | ((mb & ((1u << d) - 1)) != 0);
  }
  int e = (int)ea;
  uint32_t m;
  if (!((a ^ b) & SIGN)) {
    m = ma + mb;
    if (m & 0x08000000u) {  // carried out of bit 26
      m = (m >> 1) | (m & 1);
      e++;
    }
  } else {
    m = ma - mb;
    if (!m) return 0;  // x - x = +0
    int sh = clz32(m) - 5;  // bring the leading 1 up to bit 26
    if (sh > e - 1) sh = e - 1;  // ... but not below the subnormal exponent
    if (sh > 0) {
      m <<= sh;
      e -= sh;
    }
  }
  return pack(sign, e, m);
}

CGLP_FLOAT_FN(__addsf3)
float __addsf3(float a, float b) {
  Bits x = {a}, y = {b}, r;
  r.u = addBits(x.u, y.u);
  return r.f;
}

CGLP_FLOAT_FN(__subsf3)
float __subsf3(float a, float b) {
  Bits x = {a}, y = {b}, r;
  r.u = addBits(x.u, y.u ^ SIGN);
  return r.f;
}

CGLP_FLOAT_FN(__mulsf3)
float __mulsf3(float a, float b) {
  Bits x = {a}, y = {b}, r;
  uint32_t sign = (x.u ^ y.u) & SIGN;
  int ea = (x.u >> 23) & 0xFF, eb = (y.u >> 23) & 0xFF;
  uint32_t ma = x.u & 0x7FFFFF, mb = y.u & 0x7FFFFF;
  if (ea == 255 || eb == 255) {
    if ((ea == 255 && ma) || (eb == 255 && mb)) { r.u = QNAN; return r.f; }
    // inf * 0 is NaN, inf * anything else inf
    if ((ea == 255 && !eb && !mb) || (eb == 255 && !ea && !ma)) { r.u = QNAN; return r.f; }
    r.u = sign | 0x7F800000u;
    return r.f;
  }
  if ((!ea && !ma) || (!eb && !mb)) { r.u = sign; return r.f; }  // a zero
  if (ea) ma |= 0x800000;
  else {  // subnormal: normalize
    int sh = clz32(ma) - 8;
    ma <<= sh;
    ea = 1 - sh;
  }
  if (eb) mb |= 0x800000;
  else {
    int sh = clz32(mb) - 8;
    mb <<= sh;
    eb = 1 - sh;
  }
  uint64_t p = (uint64_t)ma * mb;  // [2^46, 2^48)
  int e = ea + eb - 127;
  if (p & (1ull << 47)) e++;
  else p <<= 1;
  // the leading 1 at bit 47: keep 24 bits + 3 guard bits, the rest sticky
  uint32_t m = (uint32_t)(p >> 21) | ((p & 0x1FFFFF) != 0);
  if (e <= 0) {  // subnormal result
    int sh = 1 - e;
    if (sh >= 27) m = m != 0;
    else m = (m >> sh) | ((m & ((1u << sh) - 1)) != 0);
    e = 1;
  }
  r.u = pack(sign, e, m);
  return r.f;
}

// int -> float, rounded to nearest even
CGLP_FLOAT_FLASH_FN(__floatsisf)
float __floatsisf(int32_t i) {
  Bits r;
  if (!i) { r.u = 0; return r.f; }
  uint32_t sign = 0, v = (uint32_t)i;
  if (i < 0) { sign = SIGN; v = 0u - v; }
  int lz = clz32(v);
  int e = 158 - lz;  // 127 + 31 - lz
  v <<= lz;  // leading 1 at bit 31
  uint32_t m = (v >> 5) | ((v & 31) != 0);  // leading 1 at bit 26
  r.u = pack(sign, e, m);
  return r.f;
}

CGLP_FLOAT_FLASH_FN(__floatunsisf)
float __floatunsisf(uint32_t v) {
  Bits r;
  if (!v) { r.u = 0; return r.f; }
  int lz = clz32(v);
  int e = 158 - lz;
  v <<= lz;
  uint32_t m = (v >> 5) | ((v & 31) != 0);
  r.u = pack(0, e, m);
  return r.f;
}

// float -> int, toward zero; out of range saturates (as libgcc's does)
CGLP_FLOAT_FN(__fixsfsi)
int32_t __fixsfsi(float a) {
  Bits x = {a};
  int e = (int)((x.u >> 23) & 0xFF) - 127;
  if (e < 0) return 0;
  if (e >= 31) {
    if (((x.u >> 23) & 0xFF) == 255 && (x.u & 0x7FFFFF)) return 0x7FFFFFFF;  // NaN
    return (x.u & SIGN) ? (int32_t)0x80000000u : 0x7FFFFFFF;
  }
  uint32_t m = (x.u & 0x7FFFFF) | 0x800000;
  uint32_t v = e >= 23 ? m << (e - 23) : m >> (23 - e);
  return (x.u & SIGN) ? -(int32_t)v : (int32_t)v;
}

CGLP_FLOAT_FLASH_FN(__fixunssfsi)
uint32_t __fixunssfsi(float a) {
  Bits x = {a};
  if (x.u & SIGN) return 0;
  int e = (int)((x.u >> 23) & 0xFF) - 127;
  if (e < 0) return 0;
  if (e >= 32) return 0xFFFFFFFFu;
  uint32_t m = (x.u & 0x7FFFFF) | 0x800000;
  return e >= 23 ? m << (e - 23) : m >> (23 - e);
}

// Comparisons, as libgcc defines them: -1 / 0 / 1 for less / equal /
// greater, and for a NaN the value that makes the comparison false.
CGLP_FLOAT_FN(cmpBits)
static int cmpBits(uint32_t a, uint32_t b, int unordered) {
  if (((a >> 23) & 0xFF) == 255 && (a & 0x7FFFFF)) return unordered;
  if (((b >> 23) & 0xFF) == 255 && (b & 0x7FFFFF)) return unordered;
  if (!((a | b) & 0x7FFFFFFFu)) return 0;  // +0 == -0
  int32_t sa = (int32_t)a, sb = (int32_t)b;
  // map sign-magnitude to two's complement order
  if (sa < 0) sa = (int32_t)(0x80000000u - (uint32_t)sa);
  if (sb < 0) sb = (int32_t)(0x80000000u - (uint32_t)sb);
  return sa < sb ? -1 : (sa > sb ? 1 : 0);
}

#define CMP_FN(name, unordered)                    \
  CGLP_FLOAT_FN(name)                              \
  int name(float a, float b) {                     \
    Bits x = {a}, y = {b};                         \
    return cmpBits(x.u, y.u, unordered);           \
  }

CMP_FN(__ltsf2, 1)
CMP_FN(__lesf2, 1)
CMP_FN(__gtsf2, -1)
CMP_FN(__gesf2, -1)
CMP_FN(__eqsf2, 1)
CMP_FN(__nesf2, 1)

CGLP_FLOAT_FLASH_FN(__unordsf2)
int __unordsf2(float a, float b) {
  Bits x = {a}, y = {b};
  return (((x.u >> 23) & 0xFF) == 255 && (x.u & 0x7FFFFF)) ||
         (((y.u >> 23) & 0xFF) == 255 && (y.u & 0x7FFFFF));
}

#endif  // CGLP_LIBGCC_FLOAT
