// Checks cglpchgame/src/cglpFloat.c against the PC's hardware float (IEEE 754
// binary32, round to nearest even): add, sub, mul, conversions, comparisons.
//   gcc -O1 -ffp-contract=off -o floattest tools/floattest/floattest.c && ./floattest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define __addsf3 t_addsf3
#define __subsf3 t_subsf3
#define __mulsf3 t_mulsf3
#define __floatsisf t_floatsisf
#define __floatunsisf t_floatunsisf
#define __fixsfsi t_fixsfsi
#define __fixunssfsi t_fixunssfsi
#define __ltsf2 t_ltsf2
#define __lesf2 t_lesf2
#define __gtsf2 t_gtsf2
#define __gesf2 t_gesf2
#define __eqsf2 t_eqsf2
#define __nesf2 t_nesf2
#define __unordsf2 t_unordsf2
#include "../../cglpchgame/src/cglpFloat.c"

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }
static float f_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t u_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static const uint32_t SPECIAL[] = {0, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x00000001,
  0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF,
  0x3F800000, 0xBF800000, 0x3F800001, 0x3F7FFFFF, 0x4B000000, 0x4AFFFFFF, 0x34000000,
  0x33800000, 0x00400000, 0x7F000000, 0x01000000, 0x0C000000};
#define NS (sizeof SPECIAL / sizeof SPECIAL[0])

static long bad;
static void check2(uint32_t a, uint32_t b) {
  volatile float fa = f_of(a), fb = f_of(b);
  float r[3] = {fa + fb, fa - fb, fa * fb};
  float t[3] = {t_addsf3(fa, fb), t_subsf3(fa, fb), t_mulsf3(fa, fb)};
  const char *op = "+-*";
  for (int i = 0; i < 3; i++) {
    if (isnan(r[i]) && isnan(t[i])) continue;
    if (u_of(r[i]) != u_of(t[i])) {
      if (bad < 10) printf("%08x %c %08x: want %08x got %08x\n", a, op[i], b, u_of(r[i]), u_of(t[i]));
      bad++;
    }
  }
  int lt = fa < fb, le = fa <= fb, gt = fa > fb, ge = fa >= fb, eq = fa == fb;
  if ((t_ltsf2(fa, fb) < 0) != lt || (t_lesf2(fa, fb) <= 0) != le || (t_gtsf2(fa, fb) > 0) != gt ||
      (t_gesf2(fa, fb) >= 0) != ge || (t_eqsf2(fa, fb) == 0) != eq || (t_nesf2(fa, fb) != 0) != !eq ||
      (t_unordsf2(fa, fb) != 0) != (isnan(fa) || isnan(fb))) {
    if (bad < 10) printf("compare %08x %08x\n", a, b);
    bad++;
  }
}

int main(void) {
  long n = 0;
  for (size_t i = 0; i < NS; i++)
    for (size_t j = 0; j < NS; j++) { check2(SPECIAL[i], SPECIAL[j]); check2(SPECIAL[i] ^ 0x80000000, SPECIAL[j]); n += 2; }
  for (long k = 0; k < 30000000; k++) {
    uint32_t a = rnd(), b;
    switch (k & 3) {
      case 0: b = rnd(); break;                                         // anything
      case 1: b = (a & 0xFF800000) ^ (rnd() & 0x83FFFFFF); break;        // close exponents
      case 2: b = (a & 0xFF800000) + ((rnd() & 0x7) << 23) + (rnd() & 0x7FFFFF); break;
      default: a &= 0x80FFFFFF; b = (rnd() & 0x80FFFFFF); break;         // tiny / subnormal
    }
    check2(a, b); n++;
  }
  printf("binary ops: %ld cases, %ld mismatches\n", n, bad);
  long cbad = 0, cn = 0;
  for (uint64_t u = 0; u < 0x100000000ull; u += 257) {
    int32_t i = (int32_t)(uint32_t)u; cn++;
    if (u_of((float)i) != u_of(t_floatsisf(i))) { if (cbad < 5) printf("floatsisf %d\n", i); cbad++; }
    if (u_of((float)(uint32_t)u) != u_of(t_floatunsisf((uint32_t)u))) { if (cbad < 5) printf("floatunsisf %u\n", (uint32_t)u); cbad++; }
    float f = f_of((uint32_t)u);
    if (!isnan(f) && fabsf(f) < 2147483520.0f && (int32_t)f != t_fixsfsi(f)) { if (cbad < 5) printf("fixsfsi %a\n", f); cbad++; }
    if (!isnan(f) && f >= 0 && f < 4294967040.0f && (uint32_t)f != t_fixunssfsi(f)) { if (cbad < 5) printf("fixunssfsi %a\n", f); cbad++; }
  }
  printf("conversions: %ld cases, %ld mismatches\n", cn, cbad);
  return (bad || cbad) ? 1 : 0;
}
