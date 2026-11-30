/* Driver for a lowered Lean module: runs leanf_0 and prints `result`. Mirrors tests/cpython/runtime/driver.c. */
#include <stdio.h>

#include "leanrt.h"

#ifdef LEANRT_HAVE_GMP
#include <gmp.h>
#endif

static LO result;

int main(void) {
  LO args;
  args.tag = LEANRT_UNIT;
  args.a = 0;
  args.b = 0;
  leanf_0(&result, &args);
  if (result.tag == LEANRT_SMALL_NAT) {
    printf("%lld\n", (long long)result.a);
  } else if (result.tag == LEANRT_BOOL) {
    printf("%s\n", result.a ? "true" : "false");
  } else if (result.tag == LEANRT_UNIT) {
    printf("()\n");
#ifdef LEANRT_HAVE_GMP
  } else if (result.tag == LEANRT_BIGNUM) {
    mpz_out_str(stdout, 10, *(mpz_t *)result.a);
    printf("\n");
#endif
  } else {
    printf("<value tag=%lld>\n", (long long)result.tag);
  }
  return 0;
}
