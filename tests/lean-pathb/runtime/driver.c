/* Driver for a lowered Lean module: runs leanf_0 and prints `result`. Mirrors tests/cpython/runtime/driver.c. */
#include <pthread.h>
#include <stdio.h>

#include "leanrt.h"

#ifdef LEANRT_HAVE_GMP
#include <gmp.h>
#endif

/* Lowered code keeps each frame's register slots on the C stack, so non-tail recursion depth
 * is bounded by the stack size (about 190 bytes per boxed call, 80 per unboxed one). The
 * default 8 MiB main stack gives about 43k boxed frames. leanf_0 therefore runs on a thread
 * with a 512 MiB stack; pages are committed lazily, so the reservation costs nothing up front. */
#define DRIVER_STACK_BYTES ((size_t)512 << 20)

static LO result;

static void *run_module(void *unused) {
  LO args;
  (void)unused;
  // The initial World token: IO mains take it as their world parameter;
  // pure mains take no params and never read this.
  args = LEANRT_BOX(leanrt_world_token());
  leanf_0(&result, &args);
  return NULL;
}

int main(void) {
  pthread_attr_t attr;
  pthread_t th;
  if (pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, DRIVER_STACK_BYTES) == 0 &&
      pthread_create(&th, &attr, run_module, NULL) == 0) {
    pthread_join(th, NULL);
  } else {
    run_module(NULL);
  }
  pthread_attr_destroy(&attr);

  // Scalars (Nat, Bool and Unit alike) print as their number.
  if (LEANRT_IS_SCALAR(result)) {
    printf("%lld\n", (long long)LEANRT_UNBOX(result));
#ifdef LEANRT_HAVE_GMP
  } else if (LEANRT_IS_HEAP(result) && ((const int64_t *)(uintptr_t)result)[1] == LEANRT_BIGNUM) {
    const void *z = leanrt_bignum_mpz(&result);
    if (!z) {
      printf("<bad bignum>\n");
    } else {
      mpz_out_str(stdout, 10, (const __mpz_struct *)z);
      printf("\n");
    }
#endif
  } else {
    printf("<heap kind=%lld>\n", LEANRT_IS_HEAP(result) ? (long long)((const int64_t *)(uintptr_t)result)[1] : -1LL);
  }
  // The result is owned here: release it (a no-op for scalars), so a bignum result is not reported as leaked.
  leanrt_dec(&result);
  return 0;
}
