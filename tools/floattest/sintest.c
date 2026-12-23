// Checks the sinf()/cosf() of cglpchgame/src/cglpMath.c against double sin()/cos():
// the largest error in ulps for |x| < 8192.
//   gcc -O1 -ffp-contract=off -o sintest tools/floattest/sintest.c -lm && ./sintest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define floorf t_floorf
#define ceilf t_ceilf
#define sqrtf t_sqrtf
#define fmodf t_fmodf
#define sinf t_sinf
#define cosf t_cosf
#define __ieee754_sqrtf h_sqrt
#define __ieee754_fmodf h_fmod
#define __ieee754_rem_pio2f h_rem
#define __kernel_sinf h_ksin
#define __kernel_cosf h_kcos
float h_sqrt(float x) { return x; }
float h_fmod(float x, float y) { return x; }
int32_t h_rem(float x, float *y) { y[0] = y[1] = 0; return 0; }
float h_ksin(float x, float y, int i) { return 0; }
float h_kcos(float x, float y) { return 0; }
#define CGLP_MATH_ALL
#include "../../cglpchgame/src/cglpMath.c"
#undef sinf
#undef cosf

static double ulps(float got, double want) {
  float w = (float)want;
  float next = nextafterf(fabsf(w), INFINITY);
  double ulp = (double)next - (double)fabsf(w);
  return fabs((double)got - want) / ulp;
}

int main(void) {
  double worstS = 0, worstC = 0; float wxS = 0, wxC = 0; long n = 0, over1 = 0;
  for (uint32_t u = 0; u < 0x46000000u; u += 61) {   // 0 .. 8192, all magnitudes
    for (int s = 0; s < 2; s++) {
      uint32_t b = u | (s ? 0x80000000u : 0); float x; memcpy(&x, &b, 4);
      float gs = t_sinf(x), gc = t_cosf(x);
      double es = ulps(gs, sin((double)x)), ec = ulps(gc, cos((double)x));
      if (es > worstS) { worstS = es; wxS = x; }
      if (ec > worstC) { worstC = ec; wxC = x; }
      if (es > 1 || ec > 1) over1++;
      n++;
    }
  }
  printf("%ld values: sin worst %.2f ulp (x=%.9g), cos worst %.2f ulp (x=%.9g); %ld over 1 ulp\n",
         n, worstS, wxS, worstC, wxC, over1);
  return 0;
}
