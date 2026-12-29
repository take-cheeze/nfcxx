// The halves that keep their floats (nfc_hr, nfc_hpk of lib/cuda/cpu/nfcxx_kernel.h; tests/cuda/cpu/run.sh): for every float, or
// every STEP-th one (the first argument; 1 is all of them, on 64 threads), they are the conversions' results, and with F16C the
// processor's conversions are the software's.
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#define NFC_NATIVE_HALF 0
#include "nfcxx_kernel.h"
#ifdef __F16C__
#include <immintrin.h>
#endif
static unsigned long long bad[64], step = 1;
static void *run(void *p) {
  const unsigned t = (unsigned)(unsigned long)p;
  for (unsigned long long i = ((unsigned long long)t << 26) + t % step; i < ((unsigned long long)t + 1) << 26; i += step) {
    const f32 x = nfc_f32_of((u32)i);
    const u16 h = nfc_f2h_rn(0, x);
    const f32 r = nfc_h2f(0, h);
    if (nfc_u32_of(nfc_hr(x)) != nfc_u32_of(r)) bad[t]++;
    if (nfc_hpk(x) != h) bad[t]++;
    if (nfc_hpk(nfc_hr(x)) != h) bad[t]++;
#ifdef __F16C__
    if (_cvtss_sh(x, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC) != h) bad[t]++;
#endif
  }
  return 0;
}
int main(int argc, char **argv) {
  pthread_t th[64];
  if (argc > 1) step = strtoull(argv[1], 0, 10);
  if (!step) step = 1;
  for (unsigned long t = 0; t < 64; t++) pthread_create(&th[t], 0, run, (void *)t);
  unsigned long long n = 0;
  for (int t = 0; t < 64; t++) { pthread_join(th[t], 0); n += bad[t]; }
  unsigned long long m = 0;
#ifdef __F16C__
  for (u32 h = 0; h < 65536; h++) {
    const int snan = (h & 0x7c00) == 0x7c00 && (h & 0x3ff) && !(h & 0x200);
    if (!snan && nfc_u32_of(_cvtsh_ss((u16)h)) != nfc_u32_of(nfc_h2f(0, (u16)h))) m++;
  }
#endif
  printf("%s every %llu-th float: %llu differ; %llu halves differ from the processor's\n", n || m ? "FAIL" : "ok  ", step, n, m);
  return n || m;
}
